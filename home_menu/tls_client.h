#pragma once
// A TLS client over a socket that is already connected, through Windows (Schannel: today's protocols and
// ciphers), for ssl:C (ssl.cpp). It goes as far as the socket allows: with a non-blocking one every call may
// answer AGAIN and is made again later, as the console's. Include after SECURITY_WIN32 is defined.

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wincrypt.h>
#include <schannel.h>
#include <security.h>
#include <sspi.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace tls_client {

enum class Result { Ok, Again, Closed, Failed, Untrusted };

struct Trust {
    bool verify = true;    // the certificate at all
    bool name = true;      // that it is for the host asked for
    bool windows = false;  // also what Windows trusts (else only `roots`)
    bool any_root = false; // whoever signed it (Nintendo's own servers: their authority isn't in Windows)
    std::vector<std::vector<uint8_t>> roots; // the program's certificate authorities, DER
};

class Client {
public:
    Client(SOCKET socket, const std::string &host, Trust trust, PCCERT_CONTEXT own = nullptr)
        : s(socket), target(host.begin(), host.end()), trust(std::move(trust)), own(own) {}
    ~Client() {
        if (has_context) DeleteSecurityContext(&context);
        if (has_cred) FreeCredentialsHandle(&cred);
    }
    Client(const Client &) = delete;
    Client &operator=(const Client &) = delete;

    SECURITY_STATUS status = SEC_E_OK; // Windows' reason, for the log
    DWORD chain_errors = 0;

    Result handshake() {
        if (open) return Result::Ok;
        if (!has_cred && !credentials()) return Result::Failed;
        const DWORD flags = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY | ISC_REQ_ALLOCATE_MEMORY |
                            ISC_REQ_STREAM | ISC_REQ_EXTENDED_ERROR | ISC_REQ_USE_SUPPLIED_CREDS;
        for (;;) {
            if (const Result r = send_pending(); r != Result::Ok) return r;
            if (done) return finish();
            if (has_context && (in.empty() || need_more)) {
                if (const Result r = receive(); r != Result::Ok) return r == Result::Closed ? Result::Failed : r;
                need_more = false;
            }
            SecBuffer input[2] = {{ULONG(in.size()), SECBUFFER_TOKEN, in.data()}, {0, SECBUFFER_EMPTY, nullptr}};
            SecBufferDesc in_desc{SECBUFFER_VERSION, 2, input};
            SecBuffer out{0, SECBUFFER_TOKEN, nullptr};
            SecBufferDesc out_desc{SECBUFFER_VERSION, 1, &out};
            DWORD attributes = 0;
            const bool first = !has_context;
            status = InitializeSecurityContextW(&cred, first ? nullptr : &context, target.data(), flags, 0, 0, first ? nullptr : &in_desc,
                                                0, first ? &context : nullptr, &out_desc, &attributes, nullptr);
            if (first && !FAILED(status)) has_context = true;
            if (out.pvBuffer) {
                const auto *p = static_cast<const uint8_t *>(out.pvBuffer);
                pending.insert(pending.end(), p, p + out.cbBuffer);
                FreeContextBuffer(out.pvBuffer);
            }
            if (status == SEC_E_INCOMPLETE_MESSAGE) {
                need_more = true;
                continue;
            }
            if (status == SEC_I_INCOMPLETE_CREDENTIALS) continue; // it asks for a certificate: go on without
            if (FAILED(status)) {
                send_pending(); // the alert that says why
                return Result::Failed;
            }
            if (!first) {
                if (input[1].BufferType == SECBUFFER_EXTRA) in.erase(in.begin(), in.end() - ptrdiff_t(input[1].cbBuffer));
                else in.clear();
            }
            if (status == SEC_E_OK) done = true;
        }
    }

    // what has come, up to n bytes (got: how many); peek: it stays to be read again
    Result read(uint8_t *to, size_t n, bool peek, size_t &got) {
        got = 0;
        if (!open) return Result::Failed;
        while (plain.empty()) {
            if (closed) return Result::Closed;
            if (!in.empty() && !need_more) {
                if (!decrypt()) return Result::Failed;
                continue;
            }
            const Result r = receive();
            if (r == Result::Closed) closed = true;
            if (r != Result::Ok) return r;
            need_more = false;
        }
        got = std::min(n, plain.size());
        std::memcpy(to, plain.data(), got);
        if (!peek) plain.erase(plain.begin(), plain.begin() + ptrdiff_t(got));
        return Result::Ok;
    }

    // all n bytes are taken, or none of them (AGAIN)
    Result write(const uint8_t *p, size_t n) {
        if (!open) return Result::Failed;
        if (const Result r = send_pending(); r != Result::Ok) return r;
        while (n) {
            const size_t k = std::min<size_t>(n, sizes.cbMaximumMessage);
            std::vector<uint8_t> b(sizes.cbHeader + k + sizes.cbTrailer);
            std::memcpy(b.data() + sizes.cbHeader, p, k);
            SecBuffer parts[4] = {{sizes.cbHeader, SECBUFFER_STREAM_HEADER, b.data()},
                                  {ULONG(k), SECBUFFER_DATA, b.data() + sizes.cbHeader},
                                  {sizes.cbTrailer, SECBUFFER_STREAM_TRAILER, b.data() + sizes.cbHeader + k},
                                  {0, SECBUFFER_EMPTY, nullptr}};
            SecBufferDesc desc{SECBUFFER_VERSION, 4, parts};
            status = EncryptMessage(&context, 0, &desc, 0);
            if (status != SEC_E_OK) return Result::Failed;
            pending.insert(pending.end(), b.data(), b.data() + parts[0].cbBuffer + parts[1].cbBuffer + parts[2].cbBuffer);
            p += k, n -= k;
        }
        const Result r = send_pending();
        return r == Result::Again ? Result::Ok : r; // the rest goes with the next call
    }

    bool cipher(std::string &protocol, std::string &suite) {
        SecPkgContext_ConnectionInfo info{};
        if (!open || QueryContextAttributesW(&context, SECPKG_ATTR_CONNECTION_INFO, &info) != SEC_E_OK) return false;
        protocol = info.dwProtocol & SP_PROT_TLS1_2 ? "TLSv1.2" : info.dwProtocol & SP_PROT_TLS1_1 ? "TLSv1.1" : info.dwProtocol & SP_PROT_TLS1_0 ? "TLSv1" : "SSLv3";
        suite = (info.aiCipher == CALG_AES_256 ? "AES256" : info.aiCipher == CALG_AES_128 ? "AES128" : info.aiCipher == CALG_3DES ? "DES-CBC3" : "RC4");
        suite += info.aiHash == CALG_MD5 ? "-MD5" : "-SHA";
        return true;
    }

private:
    SOCKET s;
    std::wstring target;
    Trust trust;
    PCCERT_CONTEXT own;
    CredHandle cred{};
    CtxtHandle context{};
    bool has_cred = false, has_context = false, need_more = false, done = false, open = false, closed = false;
    SecPkgContext_StreamSizes sizes{};
    std::vector<uint8_t> in, plain, pending; // received; decrypted; to send

    bool credentials() {
        SCHANNEL_CRED sc{};
        sc.dwVersion = SCHANNEL_CRED_VERSION;
        sc.dwFlags = SCH_CRED_NO_DEFAULT_CREDS | SCH_CRED_MANUAL_CRED_VALIDATION; // checked in finish()
        if (own) sc.cCreds = 1, sc.paCred = &own;
        status = AcquireCredentialsHandleW(nullptr, const_cast<wchar_t *>(UNISP_NAME_W), SECPKG_CRED_OUTBOUND, nullptr, &sc, nullptr,
                                           nullptr, &cred, nullptr);
        return has_cred = status == SEC_E_OK;
    }

    Result send_pending() {
        size_t at = 0;
        Result r = Result::Ok;
        while (at < pending.size()) {
            const int sent = ::send(s, reinterpret_cast<const char *>(pending.data() + at), int(std::min<size_t>(pending.size() - at, 1 << 20)), 0);
            if (sent <= 0) {
                r = WSAGetLastError() == WSAEWOULDBLOCK ? Result::Again : Result::Failed;
                break;
            }
            at += size_t(sent);
        }
        pending.erase(pending.begin(), pending.begin() + ptrdiff_t(at));
        return r;
    }

    Result receive() {
        uint8_t buffer[16384];
        const int got = ::recv(s, reinterpret_cast<char *>(buffer), sizeof buffer, 0);
        if (got == 0) return Result::Closed;
        if (got < 0) return WSAGetLastError() == WSAEWOULDBLOCK ? Result::Again : Result::Failed;
        in.insert(in.end(), buffer, buffer + got);
        return Result::Ok;
    }

    bool decrypt() {
        SecBuffer parts[4] = {{ULONG(in.size()), SECBUFFER_DATA, in.data()}, {0, SECBUFFER_EMPTY, nullptr}, {0, SECBUFFER_EMPTY, nullptr}, {0, SECBUFFER_EMPTY, nullptr}};
        SecBufferDesc desc{SECBUFFER_VERSION, 4, parts};
        status = DecryptMessage(&context, &desc, 0, nullptr);
        if (status == SEC_E_INCOMPLETE_MESSAGE) return need_more = true;
        if (status == SEC_I_CONTEXT_EXPIRED) { // the other side said goodbye
            in.clear();
            return closed = true;
        }
        if (status != SEC_E_OK) return false; // also a renegotiation: nothing asks for one any more
        std::vector<uint8_t> rest;
        for (const SecBuffer &b : parts) {
            const auto *d = static_cast<const uint8_t *>(b.pvBuffer);
            if (b.BufferType == SECBUFFER_DATA) plain.insert(plain.end(), d, d + b.cbBuffer);
            if (b.BufferType == SECBUFFER_EXTRA) rest.assign(d, d + b.cbBuffer);
        }
        in = std::move(rest);
        return true;
    }

    Result finish() {
        status = QueryContextAttributesW(&context, SECPKG_ATTR_STREAM_SIZES, &sizes);
        if (status != SEC_E_OK) return Result::Failed;
        if (trust.verify && !trusted()) return Result::Untrusted;
        open = true;
        return Result::Ok;
    }

    bool trusted() {
        PCCERT_CONTEXT site = nullptr;
        if (QueryContextAttributesW(&context, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &site) != SEC_E_OK || !site) return false;
        HCERTSTORE extra = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, CERT_STORE_CREATE_NEW_FLAG, nullptr);
        for (const auto &der : trust.roots)
            CertAddEncodedCertificateToStore(extra, X509_ASN_ENCODING, der.data(), DWORD(der.size()), CERT_STORE_ADD_ALWAYS, nullptr);
        for (PCCERT_CONTEXT c = nullptr; (c = CertEnumCertificatesInStore(site->hCertStore, c));) // those the site sent
            CertAddCertificateContextToStore(extra, c, CERT_STORE_ADD_USE_EXISTING, nullptr);
        CERT_CHAIN_PARA para{};
        para.cbSize = sizeof para;
        PCCERT_CHAIN_CONTEXT chain = nullptr;
        bool ok = CertGetCertificateChain(nullptr, site, nullptr, extra, &para, 0, nullptr, &chain);
        if (ok) {
            chain_errors = chain->TrustStatus.dwErrorStatus;
            bool given = false; // one of the program's authorities is in the chain
            for (DWORD i = 0; i < chain->rgpChain[0]->cElement; i++) {
                PCCERT_CONTEXT c = chain->rgpChain[0]->rgpElement[i]->pCertContext;
                for (const auto &der : trust.roots)
                    given |= der.size() == c->cbCertEncoded && !std::memcmp(der.data(), c->pbCertEncoded, der.size());
            }
            constexpr DWORD UNKNOWN_ROOT = CERT_TRUST_IS_UNTRUSTED_ROOT | CERT_TRUST_IS_PARTIAL_CHAIN;
            if (given || trust.any_root) ok = !(chain_errors & ~UNKNOWN_ROOT);
            else ok = trust.windows && !chain_errors;
        }
        if (ok && trust.name) {
            HTTPSPolicyCallbackData https{};
            https.cbStruct = sizeof https, https.dwAuthType = AUTHTYPE_SERVER;
            https.pwszServerName = target.data();
            CERT_CHAIN_POLICY_PARA policy{};
            policy.cbSize = sizeof policy, policy.pvExtraPolicyPara = &https;
            policy.dwFlags = CERT_CHAIN_POLICY_ALLOW_UNKNOWN_CA_FLAG; // decided above
            CERT_CHAIN_POLICY_STATUS result{};
            result.cbSize = sizeof result;
            ok = CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, chain, &policy, &result);
            // a partial chain was decided above too, and the name isn't looked at in one
            if (ok && result.dwError == DWORD(CERT_E_CHAINING) && (chain_errors & CERT_TRUST_IS_PARTIAL_CHAIN)) ok = named(site);
            else if (ok && result.dwError) chain_errors = result.dwError, ok = false;
        }
        if (chain) CertFreeCertificateChain(chain);
        CertCloseStore(extra, 0);
        CertFreeCertificateContext(site);
        return ok;
    }

    // the site's certificate names the host (its alternative names, *.x too; without any, its common name)
    bool named(PCCERT_CONTEXT site) const {
        std::vector<wchar_t> names(4096);
        const DWORD n = CertGetNameStringW(site, CERT_NAME_DNS_TYPE, CERT_NAME_SEARCH_ALL_NAMES_FLAG, nullptr, names.data(), DWORD(names.size()));
        for (size_t at = 0; at + 1 < n && names[at];) {
            const std::wstring name(&names[at]);
            at += name.size() + 1;
            if (!_wcsicmp(name.c_str(), target.c_str())) return true;
            const size_t dot = target.find(L'.');
            if (name.size() > 2 && name[0] == L'*' && dot != std::wstring::npos && !_wcsicmp(name.c_str() + 1, target.c_str() + dot)) return true;
        }
        return false;
    }
};

} // namespace tls_client
