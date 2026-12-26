#pragma once
// The console's client certificate ClCertA (ctr-common-1, tools/extract_clcert.py writes it to the
// identity folder as ctr-common-1-cert.der and ctr-common-1-key.der), for Schannel/WinHTTP: the
// certificate with its private key in a key container of this user's. Nintendo's servers that ask
// for it: NASC (friends.cpp) and the eShop's (http:C's default client certificate 0x40, http.cpp).
// Windows only.

#include <windows.h>
#include <wincrypt.h>
#include <winhttp.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>
#include <algorithm>
#include <cstdlib>

// HOME_NO_SERVERS=1 (tests): every request to a server fails as with the server down, and nothing leaves the PC
// (a port instead of 1: a pretend server on that port of this PC)
inline int pretend_port() {
    const char *value = std::getenv("HOME_NO_SERVERS");
    return value ? std::max(1, std::atoi(value)) : 0;
}
inline HINTERNET connect_outside(HINTERNET session, const wchar_t *host, INTERNET_PORT port) {
    static const int none = pretend_port();
    return none ? WinHttpConnect(session, L"127.0.0.1", INTERNET_PORT(none > 1 ? none : 9), 0) : WinHttpConnect(session, host, port, 0);
}

namespace client_cert {

struct ClientCertificate {
    PCCERT_CONTEXT context = nullptr;
    HCRYPTPROV provider = 0;
    ClientCertificate() = default;
    ClientCertificate(const ClientCertificate &) = delete;
    ClientCertificate &operator=(const ClientCertificate &) = delete;
    ~ClientCertificate() {
        if (context) CertFreeCertificateContext(context);
        if (provider) CryptReleaseContext(provider, 0);
    }

    static std::vector<uint8_t> read(const std::filesystem::path &path) {
        std::ifstream f(path, std::ios::binary);
        return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
    }

    bool load(const std::filesystem::path &identity) {
        return load(read(identity / "ctr-common-1-cert.der"), read(identity / "ctr-common-1-key.der"), L"HomeMenu3DS-ClCertA");
    }
    // a certificate and its RSA key, both DER; `container` must outlive this
    bool load(const std::vector<uint8_t> &cert, const std::vector<uint8_t> &key, const wchar_t *container) {
        if (cert.empty() || key.empty()) return false;
        if (!CryptAcquireContextW(&provider, container, MS_ENH_RSA_AES_PROV_W, PROV_RSA_AES, CRYPT_SILENT) &&
            !CryptAcquireContextW(&provider, container, MS_ENH_RSA_AES_PROV_W, PROV_RSA_AES,
                                  CRYPT_NEWKEYSET | CRYPT_SILENT))
            return false;
        BYTE *blob = nullptr;
        DWORD blob_size = 0;
        if (!CryptDecodeObjectEx(X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, PKCS_RSA_PRIVATE_KEY, key.data(),
                                 DWORD(key.size()), CRYPT_DECODE_ALLOC_FLAG, nullptr, &blob, &blob_size))
            return false;
        HCRYPTKEY imported = 0;
        const bool ok = CryptImportKey(provider, blob, blob_size, 0, 0, &imported);
        LocalFree(blob);
        if (!ok) return false;
        CryptDestroyKey(imported);
        context = CertCreateCertificateContext(X509_ASN_ENCODING, cert.data(), DWORD(cert.size()));
        if (!context) return false;
        CRYPT_KEY_PROV_INFO info{};
        info.pwszContainerName = const_cast<LPWSTR>(container);
        info.pwszProvName = const_cast<LPWSTR>(MS_ENH_RSA_AES_PROV_W);
        info.dwProvType = PROV_RSA_AES;
        info.dwKeySpec = AT_KEYEXCHANGE;
        return CertSetCertificateContextProperty(context, CERT_KEY_PROV_INFO_PROP_ID, 0, &info);
    }
};

} // namespace client_cert
