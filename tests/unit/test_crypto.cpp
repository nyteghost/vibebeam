#include "src/crypto.h"

#include <gtest/gtest.h>
#include <openssl/asn1.h>

TEST(CryptoCertificate, EmptySignatureIsSafe) {
  EXPECT_TRUE(crypto::signature(static_cast<const X509 *>(nullptr)).empty());
  crypto::x509_t unsigned_cert {X509_new()};
  ASSERT_TRUE(unsigned_cert);
  EXPECT_TRUE(crypto::signature(unsigned_cert).empty());
}

TEST(CryptoCertificate, GeneratedCredentialsPreservePairingContract) {
  const auto creds = crypto::gen_creds("Vibebeam test", 2048);
  auto cert = crypto::x509(creds.x509);
  auto key = crypto::pkey(creds.pkey);
  ASSERT_TRUE(cert);
  ASSERT_TRUE(key);
  EXPECT_EQ(X509_get_version(cert.get()), 2);
  EXPECT_EQ(X509_check_private_key(cert.get(), key.get()), 1);
  EXPECT_EQ(X509_verify(cert.get(), key.get()), 1);
  EXPECT_EQ(X509_NAME_cmp(X509_get_subject_name(cert.get()), X509_get_issuer_name(cert.get())), 0);
  char cn[64] {};
  ASSERT_EQ(X509_NAME_get_text_by_NID(X509_get_subject_name(cert.get()), NID_commonName, cn, sizeof(cn)), 13);
  EXPECT_STREQ(cn, "Vibebeam test");

  const ASN1_BIT_STRING *asn1 = nullptr;
  X509_get0_signature(&asn1, nullptr, cert.get());
  ASSERT_NE(asn1, nullptr);
  const auto signature = crypto::signature(cert);
  EXPECT_EQ(signature.size(), 256u);
  EXPECT_EQ(signature, std::string_view(reinterpret_cast<const char *>(ASN1_STRING_get0_data(asn1)), ASN1_STRING_length(asn1)));
  // PEM reloads must preserve the exact binary bytes used during pairing.
  auto reloaded = crypto::x509(crypto::pem(cert));
  ASSERT_TRUE(reloaded);
  EXPECT_EQ(crypto::signature(reloaded), signature);

  const std::string challenge {"pairing\0challenge", 17};
  const auto signed_challenge = crypto::sign256(key, challenge);
  ASSERT_EQ(signed_challenge.size(), 256u);
  const std::string_view proof {reinterpret_cast<const char *>(signed_challenge.data()), signed_challenge.size()};
  EXPECT_TRUE(crypto::verify256(cert, challenge, proof));
  EXPECT_FALSE(crypto::verify256(cert, "altered", proof));
}

TEST(CryptoCbc, DecryptRoundTripsAndRejectsBadInput) {
  crypto::aes_t key(16, 0x42);
  crypto::aes_t iv(16, 0x07);
  const std::string plaintext = "client microphone frame";

  crypto::cipher::cbc_t enc {key, true};
  std::vector<std::uint8_t> cipher(crypto::cipher::round_to_pkcs7_padded(plaintext.size() + 1));
  auto enc_iv = iv;
  const auto bytes = enc.encrypt(plaintext, cipher.data(), &enc_iv);
  ASSERT_EQ(bytes, 32);
  cipher.resize(bytes);
  const std::string_view cipher_view {reinterpret_cast<const char *>(cipher.data()), cipher.size()};

  crypto::cipher::cbc_t dec {key, true};
  std::vector<std::uint8_t> out;
  auto dec_iv = iv;
  ASSERT_EQ(dec.decrypt(cipher_view, out, &dec_iv), 0);
  EXPECT_EQ(std::string(out.begin(), out.end()), plaintext);

  // The context is reused across packets; a second decrypt with a fresh IV still works.
  dec_iv = iv;
  ASSERT_EQ(dec.decrypt(cipher_view, out, &dec_iv), 0);
  EXPECT_EQ(std::string(out.begin(), out.end()), plaintext);

  EXPECT_EQ(dec.decrypt(cipher_view.substr(0, 31), out, &dec_iv), -1);
  EXPECT_EQ(dec.decrypt(std::string_view {}, out, &dec_iv), -1);

  crypto::aes_t wrong_key(16, 0x43);
  crypto::cipher::cbc_t wrong {wrong_key, true};
  dec_iv = iv;
  const auto rc = wrong.decrypt(cipher_view, out, &dec_iv);
  EXPECT_TRUE(rc == -1 || std::string(out.begin(), out.end()) != plaintext);
}
