#pragma once
// The Internet Browser's secure connections, through Windows. Its own TLS (2012: TLS 1.2 with RSA key
// exchange only, RSA certificates only, roots of its day) can't talk to most sites now. A connection
// it opens to port 443 goes to a bridge here instead: the bridge reads the site's name from its
// greeting, connects to the site with Windows' TLS (Schannel: today's ciphers, Windows' roots and
// checks), and answers the Browser itself with TLS 1.2 (TLS_RSA_WITH_AES_128_GCM_SHA256) and a
// certificate for that name signed by a certificate authority of this PC's own, which is added to the
// Browser's roots (rootca.pem in its RomFS). A site whose certificate Windows rejects gets one the
// Browser doesn't trust either: it warns as on the console («012-1511»), and goes on if allowed.
//
// The authority's key and certificate are kept in <data>/browser-ca (made on first use).

#include <cstdint>
#include <filesystem>

class Dump;
struct sockaddr_in;

namespace tls_bridge {

// for this program (the Internet Browser): its RomFS trusts the authority, and connect() asks below
void enable(Dump &dump, const std::filesystem::path &data_directory);
bool enabled();
// a connection to `to` (port 443): a bridge to it starts, and `to` becomes where to connect instead
// (127.0.0.1); false: connect as it is
bool redirect(sockaddr_in &to);
// ends the bridges (the module stops)
void stop_all();

} // namespace tls_bridge
