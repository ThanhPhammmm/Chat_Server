#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>
#include <cstring>
#include <iostream>
#include <thread>
#include <atomic>
#include <string>
#include <chrono>
#include <sstream>
#include <unordered_set>
#include <vector>
#include <cstdint>

constexpr size_t LENGTH_SIZE = 4;
constexpr size_t MSG_ID_SIZE = 14;
constexpr size_t TYPE_SIZE = 1;
constexpr size_t HEADER_SIZE = LENGTH_SIZE + MSG_ID_SIZE + TYPE_SIZE;
constexpr size_t BUFFER_SIZE = 4096;
constexpr uint32_t MAX_MESSAGE_SIZE = 10 * 1024 * 1024;  // 10MB

// Message types
enum class MessageType : uint8_t {
    ACK             = 0x00,
    PRIVATE_MESSAGE = 0x01,
    BROADCAST       = 0x02,
    ERROR           = 0x03,
    RESPONSE        = 0x04,
    NOTIFICATION    = 0x05,
    COMMAND         = 0x10,
    UNKNOWN         = 0xFF
};

const std::string COMMAND_MSG_ID = "MSG_0000000000";
std::atomic<bool> running{true};
std::vector<uint8_t> message_buffer;
std::unordered_set<std::string> processed_messages;

void setNonBlocking(int fd){
    int flags = fcntl(fd, F_GETFL, 0);
    if(flags >= 0){
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
}

std::vector<uint8_t> encodeMessage(const std::string& msg_id, MessageType type, const std::string& content){
    uint32_t total_length = MSG_ID_SIZE + TYPE_SIZE + content.size();
    
    // Allocate buffer
    std::vector<uint8_t> buffer;
    buffer.reserve(LENGTH_SIZE + total_length);
    
    // 1. LENGTH (4 bytes, network order)
    uint32_t length_network = htonl(total_length);
    const uint8_t* length_ptr = reinterpret_cast<const uint8_t*>(&length_network);
    buffer.insert(buffer.end(), length_ptr, length_ptr + LENGTH_SIZE);
    
    // 2. MSG_ID (14 bytes)
    buffer.insert(buffer.end(), msg_id.begin(), msg_id.end());
    
    // 3. TYPE (1 byte)
    buffer.push_back(static_cast<uint8_t>(type));
    
    // 4. CONTENT (variable)
    buffer.insert(buffer.end(), content.begin(), content.end());
    
    return buffer;
}

void sendCommand(int sock, const std::string& command){
    // Encode command as binary message
    std::vector<uint8_t> binary_msg = encodeMessage(COMMAND_MSG_ID, MessageType::COMMAND, command);
    
    // Send
    size_t total_sent = 0;
    size_t remaining = binary_msg.size();
    
    while(remaining > 0 && running.load()){
        ssize_t sent = send(sock, binary_msg.data() + total_sent, remaining, MSG_NOSIGNAL);
        
        if(sent < 0){
            if(errno == EAGAIN || errno == EWOULDBLOCK){
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            perror("send");
            running.store(false);
            break;
        }
        
        total_sent += sent;
        remaining -= sent;
    }
}

void sendAck(int sock, const std::string& msg_id){
    // Binary ACK: [LENGTH(4)][MSG_ID(14)][TYPE(1)][NO CONTENT]
    std::vector<uint8_t> ack_message = encodeMessage(msg_id, MessageType::ACK,"");
    send(sock, ack_message.data(), ack_message.size(), MSG_NOSIGNAL);
}

bool isValidMessageId(const std::string& msg_id){
    if(msg_id.length() != MSG_ID_SIZE) return false;
    if(msg_id.substr(0, 4) != "MSG_") return false;
    
    for(size_t i = 4; i < MSG_ID_SIZE; i++){
        if(!std::isdigit(msg_id[i])) return false;
    }
    
    return true;
}

std::string typeToString(MessageType type){
    switch(type){
        case MessageType::ACK:             return "ACK";
        case MessageType::PRIVATE_MESSAGE: return "PRIVATE";
        case MessageType::BROADCAST:       return "BROADCAST";
        case MessageType::ERROR:           return "ERROR";
        case MessageType::RESPONSE:        return "RESPONSE";
        case MessageType::NOTIFICATION:    return "NOTIFICATION";
        case MessageType::COMMAND:         return "COMMAND";
        case MessageType::UNKNOWN:         return "UNKNOWN";
        default:                           return "INVALID";
    }
}

void processMessage(int sock, const std::string& msg_id, MessageType type, const std::string& content){
    if(type != MessageType::BROADCAST && processed_messages.count(msg_id)){
        std::cout << "[DEBUG] Duplicate message " << msg_id << ", sending ACK again\n";
        sendAck(sock, msg_id);
        return;
    }
    
    std::cout << "\r\033[K";
    
    switch(type){
        case MessageType::BROADCAST:
            std::cout << "📢 [BROADCAST] " << content << std::endl;
            break;
        case MessageType::PRIVATE_MESSAGE:
            std::cout << "💌 [PRIVATE] " << content << std::endl;
            break;
        case MessageType::ERROR:
            std::cout << "❌ [ERROR] " << content << std::endl;
            break;
        case MessageType::RESPONSE:
            std::cout << "📨 " << content << std::endl;
            break;
        case MessageType::NOTIFICATION:
            std::cout << "🔔 [NOTIFICATION] " << content << std::endl;
            break;
        default:
            std::cout << "📨 [" << typeToString(type) << "] " << content << std::endl;
            break;
    }
    
    std::cout << "💬 You: " << std::flush;
    
    // Record message (only for non-broadcast)
    if(type != MessageType::BROADCAST){
        processed_messages.insert(msg_id);
        
        if(processed_messages.size() > 1000){
            auto it = processed_messages.begin();
            std::advance(it, 500);
            processed_messages.erase(processed_messages.begin(), it);
        }
        sendAck(sock, msg_id);
    }
}

void parseBuffer(int sock){
    while(true){
        // Need at least LENGTH field
        if(message_buffer.size() < LENGTH_SIZE){
            return;  // Need more data
        }
        
        // Read LENGTH (network order)
        uint32_t length_network;
        std::memcpy(&length_network, message_buffer.data(), LENGTH_SIZE);
        uint32_t total_length = ntohl(length_network);
        
        // Validate length
        if(total_length > MAX_MESSAGE_SIZE){
            std::cout << "[ERROR] Message too large: " << total_length << " bytes\n";
            message_buffer.clear();
            return;
        }
        
        // Validate minimum length (MSG_ID + TYPE)
        if(total_length < MSG_ID_SIZE + TYPE_SIZE){
            std::cout << "[ERROR] Message too small: " << total_length << " bytes\n";
            message_buffer.clear();
            return;
        }
        
        // Check if we have full message
        size_t full_message_size = LENGTH_SIZE + total_length;
        if(message_buffer.size() < full_message_size){
            return;  // Need more data
        }
        
        // Extract MSG_ID (14 bytes after LENGTH)
        size_t msg_id_offset = LENGTH_SIZE;
        std::string msg_id(
            reinterpret_cast<char*>(message_buffer.data() + msg_id_offset),
            MSG_ID_SIZE
        );
        
        // Extract TYPE (1 byte after MSG_ID)
        size_t type_offset = msg_id_offset + MSG_ID_SIZE;
        uint8_t type_byte = message_buffer[type_offset];
        MessageType type = static_cast<MessageType>(type_byte);
        
        // Validate type
        if(type > MessageType::NOTIFICATION && type != MessageType::COMMAND && type != MessageType::UNKNOWN){
            type = MessageType::UNKNOWN;
        }
        
        // Extract CONTENT (remaining bytes)
        size_t content_offset = type_offset + TYPE_SIZE;
        size_t content_length = total_length - MSG_ID_SIZE - TYPE_SIZE;
        
        std::string content;
        if(content_length > 0){
            content = std::string(
                reinterpret_cast<char*>(message_buffer.data() + content_offset),
                content_length
            );
        }
        
        processMessage(sock, msg_id, type, content);
        
        message_buffer.erase(message_buffer.begin(), message_buffer.begin() + full_message_size);
    }
}

void receiveThread(int sock){
    char buffer[BUFFER_SIZE];
    
    while(running.load()){
        memset(buffer, 0, BUFFER_SIZE);
        ssize_t n = recv(sock, buffer, BUFFER_SIZE - 1, 0);
        
        if(n < 0){
            if(errno == EAGAIN || errno == EWOULDBLOCK){
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            if(running.load()){
                perror("recv");
            }
            break;
        }
        
        if(n == 0){
            std::cout << "\n\n╔════════════════════════════════════╗\n";
            std::cout <<     "║  Server closed connection          ║\n";
            std::cout <<     "╚════════════════════════════════════╝\n";
            running.store(false);
            
            message_buffer.clear();
            break;
        }
        
        const uint8_t* byte_data = reinterpret_cast<const uint8_t*>(buffer);
        message_buffer.insert(message_buffer.end(), byte_data, byte_data + n);
        
        parseBuffer(sock);
    }
}

int main(){
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if(sock < 0){
        perror("socket");
        return 1;
    }

    sockaddr_in server_addr{};
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(8080);
    
    std::cout << "╔════════════════════════════════════════════╗\n";
    std::cout << "║     Binary Protocol Chat Client            ║\n";
    std::cout << "╚════════════════════════════════════════════╝\n\n";
    
    std::cout << "Enter server IP [default: 127.0.0.1]: ";
    std::string server_ip;
    std::getline(std::cin, server_ip);
    if(server_ip.empty()) server_ip = "127.0.0.1";
    
    if(inet_pton(AF_INET, server_ip.c_str(), &server_addr.sin_addr) <= 0){
        perror("inet_pton");
        close(sock);
        return 1;
    }

    std::cout << "Connecting to " << server_ip << ":8080...\n";
    if(connect(sock, (sockaddr*)&server_addr, sizeof(server_addr)) < 0){
        perror("connect");
        close(sock);
        return 1;
    }

    std::cout << "\n╔════════════════════════════════════╗\n";
    std::cout <<     "║  ✅ Connected successfully         ║\n";
    std::cout <<     "║  🔐 Using Binary Protocol          ║\n";
    std::cout <<     "║  📝 Type 'exit' to disconnect      ║\n";
    std::cout <<     "╚════════════════════════════════════╝\n\n";

    setNonBlocking(sock);
    std::thread recv_thread(receiveThread, sock);

    std::string msg;
    while(running.load()){
        std::cout << "💬 You: " << std::flush;
        std::getline(std::cin, msg);
        
        if(!running.load()) break;
        
        if(msg == "exit" || msg == "quit"){
            running.store(false);
            break;
        }
        
        if(msg.empty()) continue;
        
        if(msg.size() > 1000000){  // 1MB limit for commands
            std::cout << "⚠️  Message too long (max 1MB)\n";
            continue;
        }
        
        sendCommand(sock, msg);
    }

    running.store(false);
    shutdown(sock, SHUT_RDWR);

    if(recv_thread.joinable()){
        recv_thread.join();
    }
    close(sock);
    
    std::cout << "\n╔════════════════════════════════════╗\n";
    std::cout <<     "║  👋 Disconnected from server       ║\n";
    std::cout <<     "╚════════════════════════════════════╝\n";
    
    return 0;
}