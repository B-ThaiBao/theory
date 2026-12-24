#pragma once

#include "precomp.h"

#include <string>
#include <iostream>
#include <fstream>

using EVP_MD_CTX_UNQ = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
template <typename T, auto fn>
using unique_ptr_deleter = std::unique_ptr<T, std::integral_constant<decltype(fn), fn>>;

typedef unique_ptr_deleter<EVP_MD_CTX, &EVP_MD_CTX_free> EVP_MD_CTX_unique_ptr;
typedef unique_ptr_deleter<RSA, &RSA_free> RSA_unique_ptr;

using EVP_PKEY_unique_ptr = unique_ptr_deleter<EVP_PKEY, &EVP_PKEY_free>;
using BIO_unique_ptr = unique_ptr_deleter<BIO, &BIO_free>;

inline std::vector<uint8_t> HexStringToBin(std::string hex)
{
    std::vector<uint8_t> bin;
    for (uint32_t i = 0; i < hex.length() / 2; ++i) {
        uint32_t num;
        std::stringstream ss;
        ss << std::hex << hex.substr(i << 1, 2);
        ss >> num;
        bin.push_back(static_cast<uint8_t>(num));
    }
    return bin;
}

inline EVP_PKEY_unique_ptr CreatePublicRSA(const std::string &pem_key) {
	BIO_unique_ptr bio(BIO_new_mem_buf(pem_key.data(), static_cast<int>(pem_key.size())));
	if (!bio) {
		return nullptr;
	}

	EVP_PKEY_unique_ptr pkey(PEM_read_bio_PUBKEY(bio.get(), nullptr, nullptr, nullptr));
	if (!pkey) {
		return nullptr;
	}

	if (EVP_PKEY_base_id(pkey.get()) != EVP_PKEY_RSA) {
		return nullptr;
	}

	return pkey;
}

inline std::string MakeOpenSslError()
{
    std::string err;
    while (true) {
        auto code = ERR_get_error();
        if (code == 0)
            break;
        char sslErrorBuff[1 + (120 * 2)]; // ssl doc says: "buf must be at least 120 bytes long."
        sslErrorBuff[sizeof(sslErrorBuff) - 1] = '\0'; // always keep null at end
        ERR_error_string_n(code, sslErrorBuff, sizeof(sslErrorBuff) - 1);
        if (err.length() > 1)
            err += "\n";
        err += sslErrorBuff;
    }

    if (err.length() == 0)
        return "unknown error";

    return err;
}

inline std::pair<bool, std::string> RSAVerifySignature(EVP_PKEY *public_key, const std::vector<uint8_t> &signature, const std::string &msg) {
	EVP_MD_CTX_unique_ptr verify_ctx(EVP_MD_CTX_new());
	if (!verify_ctx) {
		return { false, MakeOpenSslError() };
	}

	if (EVP_DigestVerifyInit(verify_ctx.get(), nullptr, EVP_sha256(), nullptr, public_key) <= 0) {
		return { false, MakeOpenSslError() };
	}

	if (EVP_DigestVerifyUpdate(verify_ctx.get(), msg.data(), msg.size()) <= 0) {
		return { false, MakeOpenSslError() };
	}

	int32_t auth = EVP_DigestVerifyFinal(verify_ctx.get(), signature.data(), signature.size());
	if (auth != 1) {
		return { false, MakeOpenSslError() };
	}

	return { true, "" };
}

inline bool VerifyGenericYamlFile(std::string path, const std::string& publicKey)
{
    std::ifstream in(path, std::ios::binary);
    if (!in.good()) {
        logError("Failed to open file " + path, errno);
        return false;
    }
    std::vector<YAML::Node> docs = YAML::LoadAllFromFile(path);
    if (docs.size() != 2) {
        logError("Invalid number of yaml mode in file " + path, 0);
        return false;
    }
    try {
        // yaml-cpp do the transformation when dumping to stream, so we cannot verify origin data, so we parse its here
        YamlToJsonEventHandler handler;
        handler.Run(in);
        in.seekg(0);
        std::string plainTxt(handler._docMarks[1].pos, '\0');
        in.read(&plainTxt.front(), plainTxt.size());

        YAML::Node signatureNode = docs.at(1);
        auto signature = signatureNode["signature"].as<std::string>();
        auto signatureBin = HexStringToBin(signature);
		auto [verifySuccess, errorStr] = RSAVerifySignature(CreatePublicRSA(publicKey).get(), signatureBin, plainTxt);
		if (!verifySuccess)
            logError(simple_format("Verification failed, error: %", errorStr), 0);
        return verifySuccess;
    }
    catch (const YAML::Exception& ec) {
        logError(simple_format("Yaml parse failed, exception: %", ec.what()), 0);
        return false;
    }
    catch (const std::exception& e) {
        logError(simple_format("Yaml parse failed, exception: %", e.what()), 0);
        return false;
    }
}