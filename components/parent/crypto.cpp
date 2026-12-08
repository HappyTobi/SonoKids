#include "crypto.hpp"
#include "storage.hpp"
#include "esp_random.h"
#include "mbedtls/ecp.h"
#include "mbedtls/pk.h"
#include "mbedtls/pkcs5.h"
#include "mbedtls/oid.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/sha256.h"
#include "mbedtls/x509_crt.h"
#include <array>
#include <algorithm>
#include <cstring>

namespace sonokids::parent_detail {

bool secure_random(uint8_t* out, size_t size) {
    esp_fill_random(out, size);
    return true;
}
static int rng(void*, unsigned char* out, size_t size) {
    return secure_random(out, size) ? 0 : -1;
}

bool derive_password(const std::string& password, const Digest& salt, uint32_t rounds, Digest& result) {
    return mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256,
        reinterpret_cast<const unsigned char*>(password.data()), password.size(),
        salt.data(), salt.size(), rounds, result.size(), result.data()) == 0;
}

static bool generate(std::string& certificate, std::string& private_key) {
    mbedtls_pk_context key;
    mbedtls_pk_init(&key);
    mbedtls_x509write_cert crt;
    mbedtls_x509write_crt_init(&crt);
    std::array<unsigned char, 16> serial_bytes{};
    secure_random(serial_bytes.data(), serial_bytes.size());
    serial_bytes[0] = (serial_bytes[0] & 0x7f) | 1;
    std::array<unsigned char, 2048> cert_buf{};
    std::array<unsigned char, 512> key_buf{};
    bool ok = mbedtls_pk_setup(&key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) == 0 &&
        mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(key), rng, nullptr) == 0;
    if (ok) {
        mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
        mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
        mbedtls_x509write_crt_set_subject_key(&crt, &key);
        mbedtls_x509write_crt_set_issuer_key(&crt, &key);
        ok = mbedtls_x509write_crt_set_serial_raw(&crt, serial_bytes.data(), serial_bytes.size()) == 0 &&
            mbedtls_x509write_crt_set_subject_name(&crt, "CN=sonokids.local,O=Sonokids") == 0 &&
            mbedtls_x509write_crt_set_issuer_name(&crt, "CN=sonokids.local,O=Sonokids") == 0 &&
            mbedtls_x509write_crt_set_validity(&crt, "20240101000000", "20991231235959") == 0 &&
            mbedtls_x509write_crt_set_basic_constraints(&crt, 0, -1) == 0 &&
            mbedtls_x509write_crt_set_key_usage(&crt, MBEDTLS_X509_KU_DIGITAL_SIGNATURE) == 0;
        // DER GeneralNames: [2] dNSName "sonokids.local".
        const unsigned char san[] = {0x30, 0x10, 0x82, 0x0e,
            's','o','n','o','k','i','d','s','.','l','o','c','a','l'};
        if (ok) ok = mbedtls_x509write_crt_set_extension(&crt, MBEDTLS_OID_SUBJECT_ALT_NAME,
            MBEDTLS_OID_SIZE(MBEDTLS_OID_SUBJECT_ALT_NAME), 0, san, sizeof(san)) == 0;
        if (ok) ok = mbedtls_x509write_crt_pem(&crt, cert_buf.data(), cert_buf.size(), rng, nullptr) == 0 &&
            mbedtls_pk_write_key_pem(&key, key_buf.data(), key_buf.size()) == 0;
    }
    if (ok) {
        certificate = reinterpret_cast<const char*>(cert_buf.data());
        private_key = reinterpret_cast<const char*>(key_buf.data());
    }
    mbedtls_platform_zeroize(key_buf.data(), key_buf.size());
    mbedtls_x509write_crt_free(&crt);
    mbedtls_pk_free(&key);
    return ok;
}

bool load_identity(std::string& cert, std::string& key, std::string& fingerprint, std::string& error) {
    std::vector<uint8_t> stored;
    const auto result = read_record("tls", stored, error);
    if (result == ReadResult::error) return false;
    if (result == ReadResult::missing) {
        if (!generate(cert, key)) { error = "Cannot generate device TLS identity"; return false; }
        stored.assign(cert.begin(), cert.end());
        stored.push_back(0);
        stored.insert(stored.end(), key.begin(), key.end());
        stored.push_back(0);
        const bool ok = write_record("tls", stored.data(), stored.size(), error);
        mbedtls_platform_zeroize(stored.data(), stored.size());
        if (!ok) return false;
    } else {
        const auto first = std::find(stored.begin(), stored.end(), 0);
        if (first == stored.end() || first + 1 == stored.end() || stored.back() != 0) {
            mbedtls_platform_zeroize(stored.data(), stored.size());
            error = "Corrupt persistent TLS identity"; return false;
        }
        cert.assign(stored.begin(), first);
        key.assign(first + 1, stored.end() - 1);
        mbedtls_platform_zeroize(stored.data(), stored.size());
    }
    mbedtls_x509_crt parsed;
    mbedtls_x509_crt_init(&parsed);
    Digest digest{};
    bool ok = mbedtls_x509_crt_parse(&parsed, reinterpret_cast<const unsigned char*>(cert.c_str()), cert.size() + 1) == 0 &&
        mbedtls_sha256(parsed.raw.p, parsed.raw.len, digest.data(), 0) == 0;
    mbedtls_pk_context parsed_key;
    mbedtls_pk_init(&parsed_key);
    if (ok) ok = mbedtls_pk_parse_key(&parsed_key, reinterpret_cast<const unsigned char*>(key.c_str()),
        key.size() + 1, nullptr, 0, rng, nullptr) == 0 &&
        mbedtls_pk_check_pair(&parsed.pk, &parsed_key, rng, nullptr) == 0;
    if (ok) {
        const auto raw = hex(digest.data(), digest.size());
        fingerprint = "SHA256 ";
        for (size_t i = 0; i < raw.size(); i += 2) {
            if (i) fingerprint += ':';
            fingerprint.append(raw, i, 2);
        }
    }
    mbedtls_pk_free(&parsed_key);
    mbedtls_x509_crt_free(&parsed);
    if (!ok) { error = "Cannot validate device TLS identity"; return false; }
    error.clear();
    return true;
}

} // namespace sonokids::parent_detail
