#include "backend/native/auth_store.h"
#include "test_util.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using testutil::check;

int main()
{
    const fs::path root = fs::temp_directory_path() / "p100-auth-store-test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
#ifdef _WIN32
    _putenv_s("P100_CONFIG_DIR", root.string().c_str());
#else
    setenv("P100_CONFIG_DIR", root.string().c_str(), 1);
#endif
    const fs::path auth = root / "browser.json";
    {
        std::ofstream out(auth, std::ios::binary);
        out << R"({"cookie":"SAPISID=s; HSID=h; SID=sid; __Secure-3PAPISID=p; __Secure-1PSIDTS=old1; __Secure-3PSIDTS=old3","user-agent":"ua"})";
    }

    check(native::auth_cookie_available(), "auth file has a cookie");
    check(native::auth_session_state() == native::AuthSessionState::Unknown,
          "state starts unknown");
    native::auth_note_server_logged_in(false);
    check(native::auth_session_signed_out(), "server rejection marks signed out");
    native::auth_reset_session_state();
    check(native::auth_session_state() == native::AuthSessionState::Unknown,
          "reset clears session state");
    native::auth_note_server_logged_in(true);
    check(native::auth_session_state() == native::AuthSessionState::Valid,
          "server acceptance marks valid");

    // Persistent updates keep auth cookies, accept rotated PSIDTS, and ignore
    // both deletion directives and visitor cookies.
    const std::string sent = native::auth_cookie_header();
    native::auth_remember_set_cookies(
        {"__Secure-1PSIDTS=new1; Path=/; Secure; HttpOnly",
         "__Secure-3PSIDTS=new3; Path=/",
         "SID=; Max-Age=0; Path=/",
         "SIDCC=7; Path=/",
         "VISITOR=visitor; Path=/"},
        sent);
    const std::string jar = native::auth_cookie_header();
    check(jar.find("__Secure-1PSIDTS=new1") != std::string::npos,
          "rotated 1PSIDTS persisted");
    check(jar.find("__Secure-3PSIDTS=new3") != std::string::npos,
          "rotated 3PSIDTS persisted");
    check(jar.find("SID=sid") != std::string::npos,
          "deletion no longer wipes SID");
    check(jar.find("SIDCC=7") == std::string::npos,
          "ordinary response cookies do not overwrite the jar");
    check(jar.find("SAPISID=s") != std::string::npos,
          "base auth cookies preserved");
    check(jar.find("VISITOR=") == std::string::npos,
          "visitor cookies are not persisted");

    // A legacy runtime jar stripped by the old keepalive still recovers the
    // long-lived cookies from browser.json so rotation keeps working.
    {
        const fs::path runtime = root / ".runtime-cookies.json";
        std::ifstream in(runtime, std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
        in.close();
        const std::string piece = "SID=sid; ";
        const std::size_t at = text.find(piece);
        check(at != std::string::npos, "test runtime contains SID");
        if (at != std::string::npos)
            text.erase(at, piece.size());
        std::ofstream out(runtime, std::ios::binary | std::ios::trunc);
        out << text;
    }
    check(native::auth_cookie_header().find("SID=sid") != std::string::npos,
          "missing base auth cookies are merged back from browser.json");

    std::string transient = "A=1; B=2";
    check(native::cookie_merge_set_cookie(transient, "A=; Max-Age=0"),
          "transient jar still applies deletion");
    check(transient == "B=2", "transient jar removed A");

    check(native::auth_parse_rotation_interval(
              ")]}'\n[[\"identity.hfcr\",600],[\"di\",3]]") == 600,
          "parses server rotation cadence");
    check(native::auth_parse_rotation_interval("nothing") == 600,
          "missing cadence uses default");
    check(native::auth_parse_rotation_interval("[\"identity.hfcr\",5]") == 600,
          "absurd cadence uses default");

    fs::remove_all(root, ec);
    std::printf("auth store: all checks passed\n");
    return 0;
}
