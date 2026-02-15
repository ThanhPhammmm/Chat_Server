#pragma once

#include "Connection.h"

enum class MessageType : uint8_t{
    ACK             = 0x00,
    PRIVATE_MESSAGE = 0x01,
    BROADCAST       = 0x02,
    ERROR           = 0x03,
    RESPONSE        = 0x04,
    NOTIFICATION    = 0x05,
    UNKNOWN         = 0xFF,
    COMMAND         = 0x10
};

enum class InternalMessageType : uint8_t{
    INCOMING_MESSAGE = 0x01
};

struct IncomingMessage{
    ConnectionPtr connection;
    std::vector<uint8_t> binary_data;  // Raw binary message [LENGTH][MSG_ID][TYPE][CONTENT]
    int fd;
};

using MessagePayload = std::variant<
    IncomingMessage
>;

struct Message{
    InternalMessageType type;
    MessagePayload payload;
};