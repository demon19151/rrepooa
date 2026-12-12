#define SFERA_NO_MAIN
#include "../native/codec.cpp"
#include <chrono>
#include <random>

int main(int argc, char** argv) {
    try {
        sfera::Bytes source;
        if (argc > 1) {
            std::ifstream in(argv[1], std::ios::binary);
            source.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        } else {
            std::mt19937 rng(42);
            for (unsigned i = 0; i < 50000; ++i) {
                std::string text = "A lossless compression example. " + std::to_string(rng() % 1000) + "\n";
                source.insert(source.end(), text.begin(), text.end());
            }
            source.resize(400000);
        }
        auto check = [&](const char* name, auto encode, auto decode) {
            auto begin = std::chrono::steady_clock::now();
            auto packed = encode(source);
            auto end = std::chrono::steady_clock::now();
            auto restored = decode(packed, source.size());
            if (source != restored) throw std::runtime_error(std::string(name) + " mismatch");
            std::cout << name << " " << source.size() << " -> " << packed.size() << " in "
                      << std::chrono::duration<double>(end - begin).count() << " s\n";
        };
        check("LZ", sfera::lz_encode, sfera::lz_decode);
        check("CM", sfera::cm_encode, sfera::cm_decode);
        check("BWT", sfera::bwt_encode, sfera::bwt_decode);
        check("PPM", sfera::ppm_encode, sfera::ppm_decode);
        check("PPM order 4", sfera::ppm_encode_order4, sfera::ppm_decode_order4);
        check("PPM order 5", sfera::ppm_encode_order5_tagged, sfera::ppm_decode_order5_tagged);
        check("word dictionary", sfera::word_encode, sfera::word_decode);
        check("RLE", sfera::rle_encode, sfera::rle_decode);
        auto adaptive = sfera::record_encode(source);
        if (!adaptive.empty() && sfera::record_decode(adaptive, source.size()) != source) {
            throw std::runtime_error("adaptive record mismatch");
        }
        for (uint8_t method = 1; method < 32; ++method) {
            auto filtered = sfera::transform(source, method);
            if (sfera::transform(filtered, method, true) != source) throw std::runtime_error("Transform mismatch");
        }
        std::string csv = "salt,header,number\r\n";
        for (int i = 0; i < 10000; ++i) csv += std::to_string(i) + ",Moscow," + std::to_string(i * 17) + "\r\n";
        csv += "tail,row";
        sfera::Bytes rows(csv.begin(), csv.end());
        if (sfera::transform(sfera::transform(rows, 26), 26, true) != rows) throw std::runtime_error("Column transform mismatch");
        for (uint8_t method : {uint8_t(27), uint8_t(28), uint8_t(29), uint8_t(30), uint8_t(31)}) {
            if (sfera::transform(sfera::transform(rows, method), method, true) != rows) throw std::runtime_error("Numeric column transform mismatch");
        }
        // Very different alphabets expose range-coder and exclusion edge cases.
        std::mt19937 rng(13);
        for (unsigned alphabet : {1, 2, 3, 17, 256}) {
            sfera::Bytes data;
            for (unsigned i = 0; i < 5000; ++i) data.push_back(uint8_t(rng() % alphabet));
            if (sfera::ppm_decode(sfera::ppm_encode(data), data.size()) != data) throw std::runtime_error("PPM random mismatch");
            if (sfera::cm_decode(sfera::cm_encode(data), data.size()) != data) throw std::runtime_error("CM random mismatch");
            if (sfera::bwt_decode(sfera::bwt_encode(data), data.size()) != data) throw std::runtime_error("BWT random mismatch");
        }
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what(); return 1; }
}
