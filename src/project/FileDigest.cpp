#include "Sha256.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <memory>

// Use the OS provider for multi-gigabyte camera originals. Do not change the
// identity of an asset on cancellation, short read or provider failure.
namespace manduo::project {
std::string sha256File(const std::filesystem::path& path,const std::atomic_bool* cancel) {
    std::ifstream in(path,std::ios::binary);
    if(!in || (cancel && cancel->load())) return {};
    struct Provider {
        BCRYPT_ALG_HANDLE alg{};
        BCRYPT_HASH_HANDLE hash{};
        ~Provider() {
            if(hash) BCryptDestroyHash(hash);
            if(alg) BCryptCloseAlgorithmProvider(alg,0);
        }
    } ctx;
    if(BCryptOpenAlgorithmProvider(&ctx.alg,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0 ||
       BCryptCreateHash(ctx.alg,&ctx.hash,nullptr,0,nullptr,0,0)<0) return {};
    constexpr size_t bytes=1024*1024;
    auto buffer=std::make_unique_for_overwrite<unsigned char[]>(bytes);
    while(in) {
        if(cancel && cancel->load()) return {};
        in.read(reinterpret_cast<char*>(buffer.get()),bytes);
        if(in.gcount() && BCryptHashData(ctx.hash,buffer.get(),static_cast<ULONG>(in.gcount()),0)<0) return {};
    }
    unsigned char digest[32];
    if(in.bad() || !in.eof() || BCryptFinishHash(ctx.hash,digest,sizeof(digest),0)<0) return {};
    std::ostringstream out;
    out<<std::hex<<std::setfill('0');
    for(auto b:digest) out<<std::setw(2)<<int(b);
    return out.str();
}
}
#endif
