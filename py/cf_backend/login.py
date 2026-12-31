"""Shared browser-cookie sign-in helpers for crossfade.

Everything here is import-safe: ytmusicapi, yt-dlp, gi and Qt are imported
lazily inside the functions that need them, so the helper and its tests can
run on a machine with none of them installed.
"""

import hashlib
import json
import os
import re
import shutil
import sys
import tempfile
import threading
import time
from urllib.parse import urlparse

AUTH_COOKIE_NAMES = (
    "SAPISID", "__Secure-1PAPISID", "__Secure-3PAPISID",
    "SID", "HSID", "SSID", "APISID", "LSID",
    "__Host-1PLSID", "__Host-3PLSID",
    "__Secure-1PSID", "__Secure-3PSID",
    "SIDCC", "__Secure-1PSIDCC", "__Secure-3PSIDCC",
    "__Secure-1PSIDTS", "__Secure-3PSIDTS",
    "__Secure-1PSIDRTS", "__Secure-3PSIDRTS",
    "LOGIN_INFO",
)

PSEUDO = re.compile(r"^:[a-z-]+")
REQ_LINE = re.compile(r"^(?:GET|POST|PUT|HEAD|OPTIONS|DELETE) \S+ HTTP/")
DROP = {
    "host", "content-length", "content-encoding", "connection",
    "accept-encoding", "priority", "authority", "method", "path", "scheme",
}

DEFAULT_UA = (
    "Mozilla/5.0 (X11; Linux x86_64; rv:140.0) Gecko/20100101 Firefox/140.0"
    if sys.platform != "win32" else
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:140.0) "
    "Gecko/20100101 Firefox/140.0")


def config_dir():
    env = os.environ.get("P100_CONFIG_DIR")
    if env:
        return env
    if sys.platform == "win32":
        base = os.environ.get("APPDATA") or os.path.expanduser("~")
        return os.path.join(base, "crossfade")
    xdg = os.environ.get("XDG_CONFIG_HOME") or os.path.expanduser("~/.config")
    return os.path.join(xdg, "crossfade")


def auth_path():
    """Same resolution order as the backend: P100_AUTH_FILE, else browser.json."""
    env = os.environ.get("P100_AUTH_FILE")
    if env:
        return env
    return os.path.join(config_dir(), "browser.json")


def _secure(path, mode=0o600):
    try:
        os.chmod(path, mode)
    except OSError:
        pass


def _ensure_config_dir():
    path = config_dir()
    os.makedirs(path, exist_ok=True)
    try:
        os.chmod(path, 0o700)
    except OSError:
        pass
    return path


def _clean_colon_block(text):
    """The familiar `name: value` / cURL forms."""
    lines = []
    for line in text.splitlines():
        line = line.strip().rstrip("\\").strip()
        if (not line or PSEUDO.match(line) or REQ_LINE.match(line)
                or line.lower().startswith(("curl ", "compressed"))):
            continue
        if ":" not in line and lines:
            # Wrapped ultra-long header (usually Cookie); re-attach it.
            lines[-1] += line
            continue
        lines.append(line)

    for pair in re.findall(r"-H\s*['\"]([^'\"]+)['\"]", text):
        lines.append(pair)
    m = re.search(r"(?:-b|--cookie)\s+['\"]([^'\"]+)['\"]", text)
    if m:
        lines.append("cookie: " + m.group(1))

    out = []
    seen = set()
    for line in lines:
        name = line.split(":", 1)[0].strip().lower()
        if not name or name in DROP or ":" not in line:
            continue
        if name in seen:
            if name == "cookie":
                for i, prev in enumerate(out):
                    if prev.split(":", 1)[0].strip().lower() == "cookie":
                        prev_val = prev.split(":", 1)[1].strip().rstrip(";")
                        add_val = line.split(":", 1)[1].strip().rstrip(";")
                        out[i] = "cookie: " + prev_val + "; " + add_val
                        break
            continue
        seen.add(name)
        out.append(line)
    return "\n".join(out)


def _clean_pair_block(text):
    """Chromium DevTools "Copy request headers": name line, value line.

    Example:
        :authority
        music.youtube.com
        cookie
        SID=...; SAPISID=...
        x-goog-authuser
        0
    """
    lines = text.splitlines()
    out = []
    i = 0
    while i < len(lines):
        name = lines[i].strip()
        i += 1
        if not name:
            continue
        if name.lower().startswith("decoded") or name.startswith("message "):
            break
        if PSEUDO.match(name):
            # Pseudo-header: drop it and its value line.
            if i < len(lines):
                i += 1
            continue
        if not re.fullmatch(r"[A-Za-z0-9-]+", name):
            continue
        while i < len(lines) and not lines[i].strip():
            i += 1
        if i >= len(lines):
            break
        value = lines[i].strip()
        i += 1
        if not value or name.lower() in DROP:
            continue
        out.append(f"{name}: {value}")
    return "\n".join(out)


def clean_headers(text):
    """Turn a DevTools/HTTP/2/cURL header paste into a plain header block.

    Handles Chromium's pseudo-header view, the two-line "Copy request headers"
    form (name line followed by value line), request/status lines, cURL
    -H/-b forms, long Cookie lines wrapped by the console, and Edge's multiple
    Cookie lines (they are merged instead of dropped).
    """
    cleaned = _clean_colon_block(text)
    if "cookie" in cleaned.lower():
        return cleaned
    paired = _clean_pair_block(text)
    if "cookie" in paired.lower():
        return paired
    return cleaned


def filter_cookies(cookies):
    """Keep only the Google auth cookies, as a name -> value dict."""
    return {name: value for name, value in cookies.items()
            if name in AUTH_COOKIE_NAMES and value}


def has_secure_cookie(cookies):
    # ytmusicapi's browser auth requires this cookie specifically; SAPISID
    # alone is not enough.
    return bool(cookies.get("__Secure-3PAPISID"))


def cookie_header(cookies):
    return "; ".join(f"{k}={v}" for k, v in cookies.items())


def sapisid_authorization(cookies, ts=None):
    sapisid = cookies.get("SAPISID") or cookies.get("__Secure-3PAPISID") or ""
    if not sapisid:
        raise RuntimeError("Google did not return a SAPISID cookie")
    ts = int(time.time() if ts is None else ts)
    h = hashlib.sha1(f"{ts} {sapisid} https://music.youtube.com".encode()).hexdigest()
    parts = [f"SAPISIDHASH {ts}_{h}"]
    for name, scheme in (("__Secure-1PAPISID", "SAPISID1PHASH"),
                         ("__Secure-3PAPISID", "SAPISID3PHASH")):
        if name in cookies:
            hh = hashlib.sha1(
                f"{ts} {cookies[name]} https://music.youtube.com".encode()).hexdigest()
            parts.append(f"{scheme} {ts}_{hh}")
    return " ".join(parts)


def build_browser_headers(cookies, ua=None):
    cookies = filter_cookies(cookies)
    return {
        "cookie": cookie_header(cookies),
        "authorization": sapisid_authorization(cookies),
        "x-goog-authuser": "0",
        "origin": "https://music.youtube.com",
        "x-origin": "https://music.youtube.com",
        "referer": "https://music.youtube.com/",
        "user-agent": ua or DEFAULT_UA,
        "accept": "*/*",
        "accept-language": "en-US,en;q=0.9",
    }


def _write_private_json(path, value):
    _ensure_config_dir()
    fd, tmp = tempfile.mkstemp(prefix=".crossfade-auth-", suffix=".json",
                               dir=os.path.dirname(path) or ".")
    try:
        _secure(tmp)
        with os.fdopen(fd, "w", encoding="utf-8", newline="") as f:
            json.dump(value, f, indent=2, sort_keys=True)
        return tmp
    except Exception:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise


def _first_error_line(error):
    text = str(error).strip()
    return text.splitlines()[0][:300] if text else "unknown error"


def server_login_state(yt):
    """Whether YouTube really sees this session as signed in.

    Returns True/False when the server answers and None when the check could
    not run. A YTMusic object built from dead or mixed cookies silently sends
    anonymous requests, and get_library_playlists() then returns [] instead of
    raising -- which made every broken import report success.
    """
    try:
        response = yt._send_request("account/account_menu", {})
        tracking = response.get("responseContext", {}).get("serviceTrackingParams", [])
    except Exception:
        return None
    for service in tracking:
        if service.get("service") != "GFEEDBACK":
            continue
        for param in service.get("params", []):
            if param.get("key") == "logged_in":
                return str(param.get("value")) == "1"
    return None


def verify_auth_file(path):
    """Check a candidate auth file against the real account. Returns (ok, msg)."""
    try:
        from ytmusicapi import YTMusic
    except Exception as e:
        return False, f"ytmusicapi is not available ({e})"
    try:
        yt = YTMusic(path)
    except Exception as e:
        return False, f"Could not load the session: {_first_error_line(e)}"

    state = server_login_state(yt)
    if state is False:
        return False, ("YouTube Music reports this session as signed out. Sign in "
                       "at music.youtube.com in the browser, then import again.")
    if state is True:
        return True, "Signed in to YouTube Music."
    # The account check could not run (network or an API change). An empty
    # library reply is not proof of a session, so this path only succeeds when
    # the library call itself works, and it says so.
    try:
        yt.get_library_playlists(limit=1)
    except Exception as e:
        return False, ("Could not verify the session (network or API error): "
                       + _first_error_line(e))
    return True, "Signed in to YouTube Music (verified against the library)."


RUNTIME_COOKIES_FILE = ".runtime-cookies.json"
_RUNTIME_LOCK = threading.Lock()
_SYNC_LOCK = threading.Lock()
_SYNC_PATH = ""
_SYNC_INSTALLED = False
_SYNC_INNER = None


def auth_file_signature(text):
    """FNV-1a 64-bit signature shared with the native cookie store."""
    value = 14695981039346656037
    for byte in text.encode("utf-8"):
        value ^= byte
        value = (value * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return f"{value:016x}"


def parse_cookie_header(header):
    cookies = {}
    for part in (header or "").split(";"):
        name, sep, value = part.strip().partition("=")
        if sep and name.strip():
            cookies[name.strip()] = value.strip()
    return cookies


def _runtime_cookies_path(path):
    return os.path.join(os.path.dirname(path) or ".", RUNTIME_COOKIES_FILE)


def _load_browser_auth(path):
    # newline="" keeps CRLF intact on Windows: the native cookie store hashes
    # the raw bytes of browser.json, so translating newlines here would make
    # the two sides disagree about the snapshot signature.
    with open(path, encoding="utf-8", newline="") as f:
        text = f.read()
    data = json.loads(text)
    if not isinstance(data, dict):
        raise ValueError("auth file is not a JSON object")
    raw = data.get("cookie")
    if isinstance(raw, str):
        cookies = parse_cookie_header(raw)
    elif isinstance(raw, dict):
        cookies = {str(k): str(v) for k, v in raw.items()
                   if isinstance(v, str) and v}
    else:
        cookies = {k: v for k, v in data.items()
                   if isinstance(v, str) and v}
    return text, data, filter_cookies(cookies)


def _read_runtime_cookies(path, signature):
    try:
        with open(_runtime_cookies_path(path), encoding="utf-8") as f:
            data = json.load(f)
    except (OSError, ValueError):
        return None
    if not isinstance(data, dict) or data.get("base") != signature:
        return None
    raw = data.get("cookie")
    if not isinstance(raw, str):
        return None
    return parse_cookie_header(raw)


def _write_runtime_cookies(path, signature, cookies):
    dest = _runtime_cookies_path(path)
    os.makedirs(os.path.dirname(dest) or ".", exist_ok=True)
    payload = {"v": 1, "base": signature, "cookie": cookie_header(cookies)}
    tmp = _write_private_json(dest, payload)
    _commit(tmp, dest)


def load_runtime_cookies(path=None):
    """Current auth cookies: the rotated runtime jar when it matches browser.json."""
    path = path or auth_path()
    try:
        text, _data, base = _load_browser_auth(path)
    except (OSError, ValueError):
        return {}
    signature = auth_file_signature(text)
    runtime = _read_runtime_cookies(path, signature)
    if runtime is not None:
        return runtime
    return base


def _apply_set_cookie(cookies, set_cookie):
    first, _semi, attrs = set_cookie.partition(";")
    name, sep, value = first.strip().partition("=")
    name = name.strip()
    value = value.strip()
    if not sep or not name:
        return False
    lowered = attrs.lower()
    delete = not value or "01 jan 1970" in lowered or "01-jan-1970" in lowered
    if not delete:
        match = re.search(r"max-age\s*=\s*(-?\d+)", lowered)
        if match and int(match.group(1)) <= 0:
            delete = True
    if delete:
        if name in cookies:
            del cookies[name]
            return True
        return False
    if cookies.get(name) == value:
        return False
    cookies[name] = value
    return True


def _sync_response_cookies(path, set_cookies, sent_cookie=""):
    with _RUNTIME_LOCK:
        try:
            text, _data, base = _load_browser_auth(path)
        except (OSError, ValueError):
            return
        if not has_secure_cookie(base):
            return
        signature = auth_file_signature(text)
        runtime = _read_runtime_cookies(path, signature)
        cookies = dict(runtime) if runtime is not None else dict(base)
        sent = parse_cookie_header(sent_cookie) if sent_cookie else None
        changed = False
        for set_cookie in set_cookies:
            if sent is not None:
                first = set_cookie.partition(";")[0]
                name, sep, _value = first.strip().partition("=")
                name = name.strip()
                if not sep or not name:
                    continue
                if (name in sent) != (name in cookies):
                    continue
                if name in sent and sent[name] != cookies[name]:
                    continue
            changed = _apply_set_cookie(cookies, set_cookie) or changed
        if not changed:
            return
        try:
            _write_runtime_cookies(path, signature, cookies)
        except Exception:
            pass


def _auth_readonly():
    """True inside backend children: the native session manager is the only writer."""
    return os.environ.get("P100_AUTH_READONLY", "").strip().lower() in (
        "1", "true", "yes", "on")


def _response_set_cookies(response):
    out = []
    raw = getattr(response, "raw", None)
    headers = getattr(raw, "headers", None)
    if headers is not None:
        getlist = getattr(headers, "getlist", None)
        if callable(getlist):
            try:
                out = list(getlist("Set-Cookie") or [])
            except Exception:
                out = []
        if not out:
            get_all = getattr(headers, "get_all", None)
            if callable(get_all):
                try:
                    out = list(get_all("Set-Cookie") or [])
                except Exception:
                    out = []
        if not out:
            original = getattr(raw, "_original_response", None)
            msg = getattr(original, "msg", None)
            get_all = getattr(msg, "get_all", None)
            if callable(get_all):
                try:
                    out = list(get_all("Set-Cookie") or [])
                except Exception:
                    out = []
    if not out:
        headers = getattr(response, "headers", None) or {}
        value = headers.get("Set-Cookie") if hasattr(headers, "get") else None
        if isinstance(value, str) and value:
            out = [value]
    return out


def _auth_host(url):
    try:
        host = (urlparse(str(url)).hostname or "").lower()
    except Exception:
        return False
    return host == "youtube.com" or host.endswith(".youtube.com")


def _headers_have_browser_auth(headers):
    try:
        keys = {str(k).lower() for k in headers.keys()}
    except Exception:
        return False
    return "cookie" in keys and "authorization" in keys


def _install_cookie_sync(path):
    """Keep ytmusicapi requests on the rotated cookie jar, not a frozen file."""
    global _SYNC_PATH, _SYNC_INSTALLED, _SYNC_INNER
    with _SYNC_LOCK:
        _SYNC_PATH = path
        if _SYNC_INSTALLED:
            return
        try:
            import requests
        except Exception:
            return
        _SYNC_INNER = requests.Session.request

        def request(self, method, url, *args, **kwargs):
            sync_path = _SYNC_PATH
            used_auth = False
            sent_cookie = ""
            if sync_path and _auth_host(url):
                headers = kwargs.get("headers")
                if headers is not None and _headers_have_browser_auth(headers):
                    jar = load_runtime_cookies(sync_path)
                    auth_cookies = filter_cookies(jar)
                    if auth_cookies and has_secure_cookie(auth_cookies):
                        updated = {}
                        for key, value in headers.items():
                            if str(key).lower() in ("cookie", "authorization"):
                                continue
                            updated[key] = value
                        updated["cookie"] = cookie_header(jar)
                        updated["authorization"] = sapisid_authorization(auth_cookies)
                        kwargs["headers"] = updated
                        sent_cookie = updated["cookie"]
                        used_auth = True
            response = _SYNC_INNER(self, method, url, *args, **kwargs)
            if used_auth and not _auth_readonly():
                try:
                    rotated = _response_set_cookies(response)
                    if rotated:
                        _sync_response_cookies(sync_path, rotated, sent_cookie)
                except Exception:
                    pass
            return response

        request._crossfade_cookie_sync = True
        requests.Session.request = request
        _SYNC_INSTALLED = True


def prepare_runtime_auth(path=None):
    """Return an auth file with a fresh SAPISIDHASH, without touching the import.

    The stored ``authorization`` header embeds the timestamp used to sign it,
    so it goes stale even while the cookies are still valid. ytmusicapi uses
    the file verbatim, which made a working imported session look signed out a
    day later (the native backend recomputes the hash per request, so the two
    disagreed).

    Google also rotates __Secure-*PSIDTS/SIDCC/RTS cookies. The runtime cookie
    jar beside browser.json keeps those rotations, and the request hook below
    feeds them back into ytmusicapi requests. browser.json itself is never
    rewritten here: the app watches its mtime to detect a real sign-in and
    would otherwise restart the backend in a loop.
    """
    path = path or auth_path()
    try:
        text, data, base_cookies = _load_browser_auth(path)
    except (OSError, ValueError):
        return path
    if not has_secure_cookie(base_cookies):
        return path
    signature = auth_file_signature(text)
    runtime = _read_runtime_cookies(path, signature)
    if runtime is not None:
        cookies = runtime
    else:
        cookies = dict(base_cookies)
        if not _auth_readonly():
            try:
                _write_runtime_cookies(path, signature, cookies)
            except Exception:
                pass
    if not has_secure_cookie(cookies):
        return path
    headers = build_browser_headers(cookies, ua=data.get("user-agent"))
    for key in ("accept", "accept-language", "origin", "referer",
                "x-goog-authuser", "x-origin"):
        if data.get(key):
            headers[key] = data[key]
    dest = os.path.join(os.path.dirname(path) or ".", ".runtime-auth.json")
    try:
        tmp = _write_private_json(dest, headers)
        _commit(tmp, dest)
        _install_cookie_sync(path)
        return dest
    except Exception:
        return path


def _commit(tmp, dest):
    os.makedirs(os.path.dirname(dest) or ".", exist_ok=True)
    os.replace(tmp, dest)
    _secure(dest)


def install_from_headers(raw_headers, dest=None):
    """Parse pasted headers, verify, then atomically replace the auth file."""
    dest = dest or auth_path()
    cleaned = clean_headers(raw_headers)
    if "cookie" not in cleaned.lower():
        return False, ("No Cookie header found. Copy the request headers of a "
                       "POST request to music.youtube.com while signed in.")
    try:
        from ytmusicapi.auth.browser import setup_browser
    except Exception as e:
        return False, f"ytmusicapi is not available ({e})"
    try:
        fd, tmp = tempfile.mkstemp(prefix=".crossfade-auth-", suffix=".json",
                                   dir=os.path.dirname(dest) or ".")
        os.close(fd)
        _secure(tmp)
        setup_browser(filepath=tmp, headers_raw=cleaned)
    except Exception as e:
        try:
            if 'tmp' in locals():
                os.unlink(tmp)
        except OSError:
            pass
        return False, f"Could not parse the headers: {e}"
    ok, msg = verify_auth_file(tmp)
    if not ok:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        return False, msg
    _commit(tmp, dest)
    return True, msg


def verify_cookie_map(cookies, ua=None):
    """Verify a cookie map against YouTube Music without touching browser.json."""
    cookies = filter_cookies(cookies)
    if not has_secure_cookie(cookies):
        return False, ("The browser session is missing the __Secure-3PAPISID "
                       "cookie. Make sure you are signed in to music.youtube.com.")
    headers = build_browser_headers(cookies, ua=ua)
    try:
        tmp = _write_private_json(
            os.path.join(_ensure_config_dir(), "browser.json"), headers)
    except Exception as e:
        return False, f"Could not write the session file: {e}"
    try:
        return verify_auth_file(tmp)
    finally:
        try:
            os.unlink(tmp)
        except OSError:
            pass


def install_from_cookies(cookies, dest=None, ua=None):
    """Build browser.json from a cookie map, verify, then replace atomically."""
    dest = dest or auth_path()
    cookies = filter_cookies(cookies)
    if not has_secure_cookie(cookies):
        return False, ("The browser session is missing the __Secure-3PAPISID "
                       "cookie. Make sure you are signed in to music.youtube.com.")
    headers = build_browser_headers(cookies, ua=ua)
    try:
        tmp = _write_private_json(dest, headers)
    except Exception as e:
        return False, f"Could not write the session file: {e}"
    ok, msg = verify_auth_file(tmp)
    if not ok:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        return False, msg
    _commit(tmp, dest)
    return True, msg


# ---------------------------------------------------------------------------
# Existing browser profiles (explicit import only)
# ---------------------------------------------------------------------------

def _firefox_roots():
    home = os.path.expanduser("~")
    if sys.platform == "win32":
        appdata = os.environ.get("APPDATA") or home
        return [os.path.join(appdata, "Mozilla", "Firefox"),
                os.path.join(appdata, "librewolf")]
    return [os.path.join(home, ".mozilla", "firefox"),
            os.path.join(home, ".librewolf")]


def _firefox_cookie_dbs(root):
    import configparser
    import glob
    candidates = []
    ini = os.path.join(root, "profiles.ini")
    if os.path.exists(ini):
        cp = configparser.ConfigParser()
        try:
            cp.read(ini)
            for section in cp.sections():
                if cp.get(section, "IsRelative", fallback="1") == "1":
                    path = os.path.join(os.path.dirname(ini),
                                        cp.get(section, "Path", fallback=""))
                else:
                    path = cp.get(section, "Path", fallback="")
                if os.path.isdir(path):
                    candidates.append(path)
        except Exception:
            pass
    candidates += glob.glob(os.path.join(root, "*"))
    dbs = [os.path.join(path, "cookies.sqlite") for path in candidates]
    return [db for db in dbs if os.path.exists(db)]


def _youtube_cookie_host(host):
    return (host or "").lower().lstrip(".").endswith("youtube.com")


def prefer_youtube_cookies(rows):
    """Merge (host, name, value) rows into one map, youtube.com winning.

    Google sets different HSID/SSID/SIDCC/__Secure-*PSIDTS values per cookie
    domain. A request to music.youtube.com only accepts that host's copies, so
    mixing .google.com values in -- in any order -- makes the API treat the
    whole session as anonymous. Youtube values therefore always win; google
    values are only kept for names youtube does not have.
    """
    google, youtube = {}, {}
    for host, name, value in rows:
        if name not in AUTH_COOKIE_NAMES or not value:
            continue
        if _youtube_cookie_host(host):
            youtube[name] = value
        else:
            google[name] = value
    google.update(youtube)
    return google


def _read_firefox_cookies(db):
    """Read one cookie DB, including the live WAL sidecar.

    Firefox keeps fresh cookies in cookies.sqlite-wal while it runs, so
    copying only the main file can miss the session the user just created.
    """
    import sqlite3
    fd, tmp = tempfile.mkstemp(prefix="crossfade-cookies-", suffix=".sqlite")
    os.close(fd)
    copies = [tmp]
    try:
        shutil.copy2(db, tmp)
        for suffix in ("-wal", "-shm"):
            src = db + suffix
            if not os.path.exists(src):
                continue
            try:
                shutil.copy2(src, tmp + suffix)
                copies.append(tmp + suffix)
            except OSError:
                pass
        con = sqlite3.connect(tmp)
        try:
            rows = con.execute(
                "select host,name,value from moz_cookies "
                "where host like '%youtube.com' or host like '%google.com'"
            ).fetchall()
        finally:
            con.close()
        return prefer_youtube_cookies(rows)
    finally:
        for path in copies:
            try:
                os.unlink(path)
            except OSError:
                pass


def firefox_sessions(profile_root=None):
    """[(profile_dir, cookies)] for every Firefox profile with a session.

    Several profiles are common (a dedicated one for crossfade, the daily one,
    ...) and only one may still be valid. Verification happens per profile in
    the caller, so returning all of them is what lets an expired first profile
    fall through to a working one.
    """
    roots = [profile_root] if profile_root else _firefox_roots()
    sessions = []
    for root in roots:
        for db in _firefox_cookie_dbs(root):
            try:
                cookies = _read_firefox_cookies(db)
            except Exception:
                continue
            if cookies:
                sessions.append((os.path.dirname(db), cookies))
    return sessions


def cookies_from_firefox(profile_root=None):
    """Read a Firefox-family profile's plaintext cookie DB. Returns a dict."""
    sessions = firefox_sessions(profile_root)
    if not sessions:
        raise RuntimeError("No signed-in Firefox session was found")
    return sessions[0][1]


class _QuietYtdlpLogger:
    def debug(self, msg):
        pass

    def info(self, msg):
        pass

    def warning(self, msg):
        pass

    def error(self, msg):
        pass


def cookies_from_ytdlp_browser(browser, profile=None):
    """Extract cookies through yt-dlp (handles DPAPI/libsecret/Keychain)."""
    try:
        from yt_dlp.cookies import extract_cookies_from_browser
    except Exception as e:
        raise RuntimeError(f"yt-dlp is not available ({e})")
    try:
        jar = extract_cookies_from_browser(
            browser, profile=profile, logger=_QuietYtdlpLogger())
    except Exception as e:
        message = str(e)
        lowered = message.lower()
        if "could not copy" in lowered or "7271" in lowered:
            # yt-dlp issue #7271: the browser holds the cookie DB open, and
            # Chrome 127+ App-Bound Encryption can block this even when it is
            # closed. The paste panel is the reliable route.
            raise RuntimeError(
                f"{browser} is locking its cookie database (yt-dlp #7271). "
                "Quit the browser completely, including background processes, "
                "and retry — or use Paste request headers in Settings.") from e
        raise
    rows = []
    for cookie in jar:
        domain = (getattr(cookie, "domain", "") or "").lower()
        if "google.com" not in domain and "youtube.com" not in domain:
            continue
        rows.append((domain, cookie.name, cookie.value))
    cookies = prefer_youtube_cookies(rows)
    if not cookies:
        raise RuntimeError(f"{browser} has no signed-in YouTube session")
    return cookies
