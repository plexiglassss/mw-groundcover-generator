// Compile against the frozen previous reader too: observations must match.
#include "esp/EspReader.h"

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <stdexcept>

namespace {
using Bytes = std::string;
unsigned checks = 0;
template<class T> Bytes pod(T value) { return {reinterpret_cast<const char*>(&value), sizeof(value)}; }
Bytes sub(const char* type, const Bytes& value) { return Bytes(type, 4) + pod(uint32_t(value.size())) + value; }
Bytes rec(const char* type, const Bytes& value) { return Bytes(type, 4) + pod(uint32_t(value.size())) + pod(uint32_t(0)) + pod(uint32_t(0)) + value; }
void require(bool value, const char* description) { ++checks; if (!value) throw std::runtime_error(description); }
struct Workspace {
    std::filesystem::path root = std::filesystem::temp_directory_path() /
        ("mwgc-reader-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Workspace() { std::filesystem::create_directories(root); }
    ~Workspace() { std::error_code ec; std::filesystem::remove_all(root, ec); }
    std::filesystem::path write(const Bytes& bytes) {
        auto path = root / "fixture.esp";
        std::ofstream out(path, std::ios::binary);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!out) throw std::runtime_error("fixture write failed");
        return path;
    }
};
std::string traverse(EspReader& reader) {
    std::string result;
    for (auto record : reader) {
        result += record.type.string() + ":";
        if (record.type == "JUNK") continue;
        for (auto& value : record) {
            result += value.type.string() + "=";
            if (value.type == "NAME") result += value.readEntireSubRecord<std::string>();
            else if (value.type == "PART") result += std::to_string(value.read<uint32_t>());
            else if (value.type == "INTV") result += std::to_string(value.readEntireSubRecord<uint32_t>());
            else if (value.type == "ARRY") {
                for (auto i : value.readEntireSubRecordAsArray<uint16_t>()) result += std::to_string(i) + ",";
            }
            result += ";";
        }
        result += "|";
    }
    return result;
}
}

int main() {
    try {
        Workspace workspace;
        auto observe = [&](const std::string& name, const Bytes& bytes, const std::function<std::string(EspReader&)>& action, const std::string& expected) {
            std::string result;
            try { EspReader reader(workspace.write(bytes)); result = action(reader); }
            catch (const std::runtime_error& error) { result = "error:" + std::string(error.what()); }
            require(expected.starts_with("error:") ? result.starts_with(expected) : result == expected, ("unexpected reader result: " + name).c_str());
            std::cout << name << " => " << result << '\n';
        };
        const auto body = sub("NAME", Bytes("value\0", 6)) + sub("PART", pod(uint32_t(19)) + pod(uint32_t(999)))
            + sub("SKIP", Bytes(37, 'x')) + sub("ARRY", pod(uint16_t(2)) + pod(uint16_t(3))) + sub("INTV", pod(uint32_t(21)));
        observe("fully-read-partial-and-skipped", rec("TES3", body) + rec("JUNK", Bytes(4097, 'z')) + rec("STAT", sub("INTV", pod(uint32_t(25)))), traverse,
            "TES3:NAME=value;PART=19;SKIP=;ARRY=2,3,;INTV=21;|JUNK:STAT:INTV=25;|");
        observe("empty-file", "", traverse, "");
        observe("zero-length-records-skipped", rec("JUNK", "") + rec("JUNK", ""), traverse, "JUNK:JUNK:");
        observe("read-whole-payload", rec("CELL", body) + rec("STAT", ""), [](EspReader& reader) {
            std::string out;
            for (auto record : reader) out += record.type.string() + ":" + std::to_string(record.readPayload().size()) + ";";
            return out;
        }, "CELL:" + std::to_string(body.size()) + ";STAT:0;");
        observe("read-no-payload", rec("CELL", body) + rec("STAT", body), [](EspReader& reader) {
            std::string out; for (auto record : reader) out += record.type.string(); return out;
        }, "CELLSTAT");
        observe("peek-and-partial", rec("CELL", sub("PART", pod(uint32_t(7)) + pod(uint32_t(8))) + sub("INTV", pod(uint32_t(9)))), [](EspReader& reader) {
            auto records = reader.begin(); auto record = *records; auto values = record.begin();
            const auto peek = values.peekType();
            const auto first = (*values).read<uint32_t>(); ++values;
            const auto next = (*values).readEntireSubRecord<uint32_t>(); ++values; ++records;
            return (peek ? peek->string() : "none") + ":" + std::to_string(first) + ":" + std::to_string(next) + ":" + std::to_string(records != reader.end());
        }, "INTV:7:9:0");
        const auto emptyHeader = rec("CELL", "");
        for (std::size_t length = 1; length < 16; ++length)
            observe("truncated-header-" + std::to_string(length), emptyHeader.substr(0, length), traverse, "error:Unexpected end of file while reading record ");
        observe("bad-record-tag", rec("C@LL", ""), traverse, "error:Unexpected style of record format");
        observe("outer-record-length", Bytes("CELL", 4) + pod(uint32_t(20)) + pod(uint32_t(0)) + pod(uint32_t(0)) + "short", traverse, "error:Start of next record");
        observe("truncated-subrecord-type", rec("CELL", "NAM"), traverse, "error:Unexpected end of file while reading subrecord type");
        observe("truncated-subrecord-length", rec("CELL", "NAMEab"), traverse, "error:Unexpected end of file while reading subrecord length");
        observe("bad-subrecord-tag", rec("CELL", sub("N@ME", Bytes("x\0", 2))), traverse, "error:Unexpected style of subrecord format");
        observe("subrecord-past-file", rec("CELL", Bytes("NAME", 4) + pod(uint32_t(100)) + "short"), traverse, "error:Start of next sub record");
        observe("unterminated-string", rec("CELL", sub("NAME", "value")), traverse, "error:Expected null-terminated string subrecord");
        observe("empty-string-payload", rec("CELL", sub("NAME", "") + sub("INTV", pod(uint32_t(1)))), traverse, "error:Expected null-terminated string subrecord");
        observe("terminal-zero-length-subrecord", rec("CELL", sub("NAME", "")), traverse, "CELL:|");
        observe("wrong-fixed-length", rec("CELL", sub("INTV", pod(uint16_t(1)))), traverse, "error:Unexpected record length");
        observe("empty-array", rec("CELL", sub("ARRY", "") + sub("INTV", pod(uint32_t(1)))), traverse, "error:Unexpected empty subrecord array");
        observe("partial-array-tail", rec("CELL", sub("ARRY", pod(uint16_t(12)) + Bytes(1, 'x')) + sub("INTV", pod(uint32_t(4)))), traverse, "CELL:ARRY=12,;INTV=4;|");
        observe("subrecord-overread", rec("CELL", sub("INTV", pod(uint32_t(1))) + sub("INTV", pod(uint32_t(2)))), [](EspReader& reader) {
            auto record = *reader.begin(); auto it = record.begin(); (*it).read<uint64_t>(); ++it; return "unexpected";
        }, "error:ESP reader moved past the next subrecord start");
        observe("record-overread", rec("CELL", body) + rec("STAT", body), [](EspReader& reader) {
            auto it = reader.begin(); const auto length = (*it).length;
            reader.ifStream.seekg(std::streamoff(length + 1), std::ios::cur); ++it; return "unexpected";
        }, "error:ESP reader moved past the next record start");
        observe("read-past-eof", rec("CELL", sub("PART", Bytes(1, 'x'))), traverse, "error:Unexpected end of file while reading subrecord data");
        std::cout << "ESP reader regression: " << checks << " observations passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "ESP reader regression failed after " << checks << " checks: " << error.what() << '\n';
        return 1;
    }
}
