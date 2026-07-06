#pragma once

// 大端序字节读写工具（x86 小端 ↔ 网络大端）
// 所有函数 inline，零开销

inline void writeBE16(unsigned char* buf, unsigned short val) {
    buf[0] = (val >> 8) & 0xFF;
    buf[1] = val & 0xFF;
}

inline void writeBE32(unsigned char* buf, unsigned int val) {
    buf[0] = (val >> 24) & 0xFF;
    buf[1] = (val >> 16) & 0xFF;
    buf[2] = (val >> 8) & 0xFF;
    buf[3] = val & 0xFF;
}

inline unsigned short readBE16(const unsigned char* buf) {
    return (static_cast<unsigned short>(buf[0]) << 8) | buf[1];
}

inline unsigned int readBE32(const unsigned char* buf) {
    return (static_cast<unsigned int>(buf[0]) << 24)
         | (static_cast<unsigned int>(buf[1]) << 16)
         | (static_cast<unsigned int>(buf[2]) << 8)
         | buf[3];
}
