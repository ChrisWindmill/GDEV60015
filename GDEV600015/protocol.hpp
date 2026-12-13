#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

enum Opcode : uint8_t 
{
    // Client -> Server (0x01 - 0x7F)
    OP_JOIN_REQ       = 0x01, // [str charName][str transferTicket]
    OP_INPUT_CMD      = 0x02, // [u32 seq][f32 dx][f32 dy][u8 dashPressed]
    OP_PING           = 0x03, // [u32 clientTimeMs]

    // Server -> Client (0x80 - 0xBF)
    OP_WELCOME        = 0x80, // [u16 entityId][str zoneId][f32 x][f32 y][i32 hp][i32 score][u32 rev]
    OP_SNAPSHOT       = 0x81, // [u32 serverTick][u32 lastAckSeq][f32 hazardRadius][u8 hazardActive][u16 count] + N * [u16 id][f32 x][f32 y][i32 hp][i32 score][u8 dashing]
    OP_PONG           = 0x82, // [u32 clientTimeMs]
    OP_TRANSFER_ORDER = 0x83, // [str targetIp][u16 targetTcpPort][str targetZoneId][str ticket]
    OP_REJECTED       = 0x84  // [str reason]
};

struct Frame 
{
    uint8_t opcode = 0;
    std::vector<uint8_t> body;
};

inline std::vector<uint8_t> encodeFrame(uint8_t opcode, const std::vector<uint8_t>& body) 
{
    uint16_t len = static_cast<uint16_t>(1 + body.size());
    std::vector<uint8_t> out;

    out.reserve(2 + len);
    out.push_back(static_cast<uint8_t>(len & 0xFF));
    out.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
    out.push_back(opcode);
    out.insert(out.end(), body.begin(), body.end());

    return out;
}

class FrameDecoder 
{
public:
    enum class Status 
    {
        NeedMore,
        Frame,
        Error 
    };

    explicit FrameDecoder(size_t maxLen = 4096) : maxLen_(maxLen) 
    {
    
    }

    void feed(const uint8_t* p, size_t n) 
    { 
        buf_.insert(buf_.end(), p, p + n); 
    }

    Status next(Frame& out) 
    {
        if (error_)
        {
            return Status::Error;
        }
     
        if (buf_.size() - pos_ < 2)
        {
            return compact(Status::NeedMore);
        }

        size_t len = buf_[pos_] | (size_t(buf_[pos_ + 1]) << 8);

        if (len == 0 || len > maxLen_) 
        {
            error_ = true;
            return Status::Error;
        }

        if (buf_.size() - pos_ < 2 + len)
        {
            return compact(Status::NeedMore);
        }

        out.opcode = buf_[pos_ + 2];
        out.body.assign(buf_.begin() + pos_ + 3, buf_.begin() + pos_ + 2 + len);
        pos_ += 2 + len;
        return Status::Frame;
    }

private:
    Status compact(Status s) 
    {
        if (pos_ > 0) 
        {
            buf_.erase(buf_.begin(), buf_.begin() + pos_);
            pos_ = 0;
        }
        return s;
    }

    size_t maxLen_;
    std::vector<uint8_t> buf_;
    size_t pos_ = 0;
    bool error_ = false;
};

class Writer 
{
public:
    void u8(uint8_t v)   
    { 
        buf_.push_back(v); 
    }
    
    void u16(uint16_t v) 
    { 
        buf_.push_back(v & 0xFF); 
        buf_.push_back((v >> 8) & 0xFF); 
    }
    
    void u32(uint32_t v)
    {
        for (int i = 0; i < 4; ++i) buf_.push_back((v >> (8 * i)) & 0xFF);
    }
    
    void i32(int32_t v)  
    { 
        u32(static_cast<uint32_t>(v)); 
    }
    
    void f32(float v)    
    { 
        uint32_t b = 0; 
        std::memcpy(&b, &v, 4); 
        u32(b); 
    }
    
    void str(const std::string& s) 
    {
        u16(static_cast<uint16_t>(s.size()));
        buf_.insert(buf_.end(), s.begin(), s.end());
    }
    const std::vector<uint8_t>& bytes() const 
    { 
        return buf_;
    }

private:
    std::vector<uint8_t> buf_;
};

class Reader 
{
public:
    explicit Reader(const std::vector<uint8_t>& buf) : buf_(buf) 
    {

    }

    uint8_t u8()   
    { 
        if (!ok_ || pos_ + 1 > buf_.size()) 
        { 
            ok_ = false; return 0; 
        } 
        return buf_[pos_++]; 
    }

    uint16_t u16() 
    {
        if (!ok_ || pos_ + 2 > buf_.size())
        {
            ok_ = false; return 0; 
        }
        uint16_t v = buf_[pos_] | (uint16_t(buf_[pos_ + 1]) << 8); 
        pos_ += 2; 
        return v;
    }

    uint32_t u32() 
    {
        if (!ok_ || pos_ + 4 > buf_.size()) 
        { 
            ok_ = false; 
            return 0; 
        }

        uint32_t v = 0; 
        for (int i = 0; i < 4; ++i)
        {
            v |= (uint32_t(buf_[pos_ + i]) << (8 * i));
        }
        pos_ += 4; return v;
    }
    
    int32_t i32()  
    { 
        return static_cast<int32_t>(u32()); 
    }
    
    float f32()    
    { 
        uint32_t b = u32(); 
        float v = 0.0f; 
        std::memcpy(&v, &b, 4); 
        return v; 
    }

    std::string str() 
    {
        uint16_t len = u16();
        if (!ok_ || pos_ + len > buf_.size()) 
        { 
            ok_ = false; 
            return {}; 
        }
        std::string s(reinterpret_cast<const char*>(&buf_[pos_]), len);
        pos_ += len; return s;
    }

    bool ok() const 
    { 
        return ok_;
    }
    
    bool atEnd() const 
    { 
        return pos_ == buf_.size(); 
    }

private:
    const std::vector<uint8_t>& buf_;
    size_t pos_ = 0;
    bool ok_ = true;
};
