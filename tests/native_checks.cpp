#define SFERA_NO_MAIN
#include "../native/codec.cpp"
#include <chrono>
#include <filesystem>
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
        std::string quoted = "\"id\",\"description\",\"note\"\r\n";
        for (int i = 0; i < 40; ++i) {
            quoted += "\"" + std::to_string(i) + "\",\"line " + std::to_string(i) + "\nembedded\",\"say \"\"hi\"\"\"\r\n";
        }
        quoted += "incomplete,\"unfinished";
        sfera::Bytes quoted_rows(quoted.begin(), quoted.end());
        auto transposed = sfera::transform(quoted_rows, 26);
        if (transposed == quoted_rows || sfera::transform(transposed, 26, true) != quoted_rows) {
            throw std::runtime_error("Quoted CSV column transform mismatch");
        }
        auto numeric_filtered = sfera::transform(quoted_rows, 30);
        if (numeric_filtered == quoted_rows || sfera::transform(numeric_filtered, 30, true) != quoted_rows) {
            throw std::runtime_error("Quoted CSV numeric transform mismatch");
        }
        std::string json = "[";
        for (int i = 0; i < 120; ++i) {
            if (i) json += ',';
            json += "{\"id\":" + std::to_string(i) + ",\"name\":\"same repeated value\",\"note\":\"escaped \\\"quote\\\"\"}";
        }
        json += "]";
        sfera::Bytes json_bytes(json.begin(), json.end());
        auto json_tokens = sfera::text_token_encode(json_bytes);
        if (json_tokens.empty() || sfera::text_token_decode(json_tokens, json_bytes.size()) != json_bytes) {
            throw std::runtime_error("JSON string dictionary mismatch");
        }
        for (std::string_view name : {"file-sample_100kB.rtf", "file-sample_1MB.rtf", "file-sample_300kB.rtf", "file-sample_500kB.rtf", "sample1.rtf", "sample3.rtf"}) {
            std::ifstream input(std::filesystem::path("TestFile") / name, std::ios::binary);
            if (!input) continue;
            sfera::Bytes rtf((std::istreambuf_iterator<char>(input)), {});
            auto lanes = sfera::hex_lanes_encode(rtf, false);
            if (!lanes.empty() && sfera::hex_lanes_decode(lanes, rtf.size()) != rtf) {
                throw std::runtime_error("RTF hex lanes mismatch");
            }
            auto archive = sfera::compress(rtf);
            if (sfera::decompress(archive) != rtf) throw std::runtime_error("RTF full archive mismatch");
        }
        for (std::string_view name : {"sample-3s.wav", "sample-9s.wav", "sample-15s.wav"}) {
            std::ifstream input(std::filesystem::path("TestFile") / name, std::ios::binary);
            if (!input) continue;
            sfera::Bytes wav((std::istreambuf_iterator<char>(input)), {});
            auto archive = sfera::compress(wav);
            if (sfera::decompress(archive) != wav) throw std::runtime_error("WAV full archive mismatch");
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
