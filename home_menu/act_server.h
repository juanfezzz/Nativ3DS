// The Nintendo Network account server (https://account.nintendo.net/v1/api/), as the console's act
// module talks to it: its headers (the 3DS's client id and secret, API version 0100, the console's
// device id, serial number and region) over WinHTTP with the console's client certificate (ClCertA),
// and, on the requests that need it, the console's device certificate (X-Nintendo-Device-Cert: the
// CTCert built by tools/ctcert.py from its OTP). Everything comes from the identity folder
// (identity_dir= in userdata/settings.ini, or system_dumps/identity next to dist).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace act_server {

struct Response {
    int status = 0;     // HTTP status; 0: no answer (error: WinHTTP's)
    unsigned error = 0;
    std::string body;   // XML
    // the account server's error code (<errors><error><code>), 0 if none
    int code() const;
};

// method "GET"/"POST"/"PUT"; path after /v1/api/; form: a body of key=value& pairs (POST) or a query (GET)
Response request(const char *method, const std::string &path, const std::string &form, const std::string &authorization,
                 bool device_cert, const std::string &extra_headers = "");

// the text of the first <name>...</name> in xml (no attributes, no nesting of the same name)
std::string tag(const std::string &xml, const std::string &name);

std::string base64(const std::vector<uint8_t> &data);
std::vector<uint8_t> unbase64(const std::string &text);

// what the requests need and could not be found (the log says which)
bool ready();

// the console's, as the account and shop servers are told
std::string console_country(), console_language(), console_serial();

} // namespace act_server
