#include "EspReader.h"

#include <algorithm>
#include <cctype>

#include <fmt/format.h>

void EspReader::RecordIterator::next() {
    std::string type;
    type.resize(4);
    ifStream->read(type.data(), 4);

    if (ifStream->gcount() == 0 && ifStream->eof()) {
        nextRecordStart = EOF;
        current = std::nullopt;
        return;
    }
    if (ifStream->fail()) {
        throw std::runtime_error("Unexpected end of file while reading record type");
    }

    // Intended as a sanity check - are we actually reading something that looks like an ESP/ESM?
    // Originally this verified against a list of valid records - but OpenMW have added more so this check is relaxed to
    // check that this looks somewhat valid.
    // - isdigit allows for TES3
    // - c == '_' allows for NPC_
    if (!std::all_of(type.begin(), type.end(),[](unsigned char c){ return std::isupper(c) || std::isdigit(c) || c == '_'; })) {
        throw std::runtime_error("Unexpected style of record format in file: '" + type + "'" +
                                 " expected string to contain only case char, digit or underscore");
    }

    uint32_t length, header, flags;
    ifStream->read((char*)&length, sizeof(uint32_t));
    if (ifStream->fail()) {
        throw std::runtime_error("Unexpected end of file while reading record length");
    }
    ifStream->read((char*)&header, sizeof(uint32_t));
    if (ifStream->fail()) {
        throw std::runtime_error("Unexpected end of file while reading record header");
    }
    ifStream->read((char*)&flags, sizeof(uint32_t));
    if (ifStream->fail()) {
        throw std::runtime_error("Unexpected end of file while reading record flags");
    }
    nextRecordStart = ifStream->tellg() + std::streampos(length);
    if (nextRecordStart > fileSize) {
        throw std::runtime_error(fmt::format(
                "Start of next record ({}) exceeds file size ({}). Read length was {}",
                (long) nextRecordStart,  (long) fileSize, length
        ));
    }

    current = Record(ifStream, fileSize, nextRecordStart, type, length, header, flags);
}

void EspReader::SubRecordIterator::next() {
    std::string type;
    type.resize(4);
    ifStream->read(type.data(), 4);
    if (!ifStream->good()) {
        throw std::runtime_error("Unexpected end of file while reading subrecord type");
    }
    if (!std::all_of(type.begin(), type.end(), [](unsigned char c){ return std::isalnum(c) || c == '_'; })) {
        throw std::runtime_error("Unexpected style of subrecord format in file: '" + type + "'");
    }

    uint32_t length;
    ifStream->read((char*)&length, sizeof(uint32_t));
    if (!ifStream->good()) {
        throw std::runtime_error("Unexpected end of file while reading subrecord length");
    }

    nextSubRecordStart = ifStream->tellg() + std::streampos(length);
    if (nextSubRecordStart > fileSize) {
        throw std::runtime_error(fmt::format(
                "Start of next sub record ({}) exceeds file size ({}). Read length was {}",
                (long) nextSubRecordStart,  (long) fileSize, length
        ));
    }

    current = SubRecord(ifStream, type, length);
}