#include "TCPServer.h"

static void setNonBlock(int fd){
    int flags = fcntl(fd, F_GETFL, 0);
    if(flags < 0){
        perror("fcntl F_GETFL");
        return;
    }
    if(fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0){
        perror("fcntl F_SETFL");
    }
}

TCPServer::TCPServer(const sockaddr_in& addr, EpollInstancePtr epoll, std::shared_ptr<MessageQueue<Message>> to_router)
    : epoll_instance(epoll), 
      to_router_queue(to_router){ 
    
    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if(listen_fd < 0){
        perror("socket");
        throw std::runtime_error("Failed to create socket");
    }
    
    int opt = 1;
    if(setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0){
        perror("setsockopt");
        close(listen_fd);
        throw std::runtime_error("Failed to set socket options");
    }

    sockaddr_in server_addr{};
    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = addr.sin_addr.s_addr;
    server_addr.sin_port = addr.sin_port;

    if(bind(listen_fd, (sockaddr*)&server_addr, sizeof(server_addr)) < 0){
        perror("bind");
        close(listen_fd);
        throw std::runtime_error("Failed to bind socket");
    }
    
    if(listen(listen_fd, SOMAXCONN) < 0){
        perror("listen");
        close(listen_fd);
        throw std::runtime_error("Failed to listen on socket");
    }
    
    setNonBlock(listen_fd);
    
    LOG_DEBUG_STREAM("[INFO] Server listening on port " << ntohs(addr.sin_port));}

TCPServer::~TCPServer(){
    if(listen_fd >= 0){
        close(listen_fd);
    }
}

void TCPServer::onRead(int clientFd){
    ConnectionPtr conn = epoll_instance->getConnection(clientFd);
    if(!conn || conn->isClosed()){
        LOG_DEBUG_STREAM("Connection not found or closed for fd=" << clientFd);
        return;
    }
    
    conn->updateActivity();

    while(true){
        char buf[BUFFER_SIZE];
        ssize_t n = recv(clientFd, buf, BUFFER_SIZE - 1, 0);
        
        if(n < 0){
            if(errno == EAGAIN || errno == EWOULDBLOCK){
                break;
            }
            
            LOG_WARNING_STREAM("Recv error on fd=" << clientFd << ": " << strerror(errno));
            epoll_instance->removeFd(clientFd);
            return;
        }
        
        if(n == 0){
            epoll_instance->removeFd(clientFd);
            LOG_INFO_STREAM("Client disconnected fd=" << clientFd);
            return;
        }
        
        conn->appendReadBuffer(std::string(buf, n));
        
        if(conn->getReadBufferSize() > MAX_MESSAGE_SIZE){
            LOG_WARNING_STREAM("Read buffer too large for fd=" << clientFd << " (" << conn->getReadBufferSize() << " bytes), closing connection");
            epoll_instance->removeFd(clientFd);
            return;
        }

        LOG_DEBUG_STREAM("[TCPServer] Received " << n << " bytes from fd=" << clientFd << ", buffer size now: " << conn->getReadBufferSize());
    }
    
    while(true){
        // Need at least 4 bytes for LENGTH field
        if(conn->getReadBufferSize() < BinaryProtocol::LENGTH_SIZE){
            break;
        }
        
        // Peek at LENGTH (don't remove from buffer yet)
        std::string buffer_peek = conn->peekReadBuffer(BinaryProtocol::LENGTH_SIZE);
        uint32_t length_network;
        std::memcpy(&length_network, buffer_peek.data(), BinaryProtocol::LENGTH_SIZE);
        uint32_t total_length = ntohl(length_network);
        
        // Validate length
        if(total_length > MAX_MESSAGE_SIZE){
            LOG_WARNING_STREAM("Invalid message length " << total_length << " from fd=" << clientFd);
            epoll_instance->removeFd(clientFd);
            return;
        }
        
        // Validate minimum length (MSG_ID + TYPE)
        if(total_length < BinaryProtocol::MSG_ID_SIZE + BinaryProtocol::TYPE_SIZE){
            LOG_WARNING_STREAM("Message too small " << total_length << " from fd=" << clientFd);
            epoll_instance->removeFd(clientFd);
            return;
        }
        
        // Check if we have the full message
        size_t full_message_size = BinaryProtocol::LENGTH_SIZE + total_length;
        if(conn->getReadBufferSize() < full_message_size){
            break;  // Wait for more data
        }
        
        // Extract the full binary message
        std::string binary_msg_str = conn->extractBinaryMessage(full_message_size);
        
        // Convert to vector<uint8_t>
        std::vector<uint8_t> binary_msg(binary_msg_str.begin(), binary_msg_str.end());
        
        LOG_DEBUG_STREAM("[TCPServer] Extracted complete binary message from fd=" << clientFd << " size=" << binary_msg.size() << " bytes");
        
        // Rate limiting check
        if(conn->isRateLimited()){
            LOG_WARNING_STREAM("[RATE_LIMIT] Client fd=" << clientFd << " is sending too fast");
            continue;  // Drop message
        }
        
        conn->recordMessage();
        
        // Forward complete binary message to ChatController
        Message msg;
        msg.type = InternalMessageType::INCOMING_MESSAGE;
        msg.payload = IncomingMessage{conn, binary_msg, clientFd};
        to_router_queue->push(std::move(msg));

        LOG_DEBUG_STREAM("[TCPServer] Forwarded binary message from fd=" << clientFd << " to ChatController");
    }
}

void TCPServer::onAccept(int fd){
    while(true){
        sockaddr_in client_addr{};
        socklen_t client_len = sizeof(client_addr);
        
        int cfd = accept(fd, (sockaddr*)&client_addr, &client_len);
        
        if(cfd < 0){
            if(errno == EAGAIN || errno == EWOULDBLOCK){
                break;
            }
            LOG_ERROR_STREAM("Accept error: " << strerror(errno));
            break;
        }

        char client_ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &client_addr.sin_addr, client_ip, sizeof(client_ip));
        LOG_INFO_STREAM("New connection from " << client_ip << ":" << ntohs(client_addr.sin_port) << " fd=" << cfd);

        setNonBlock(cfd);

        auto conn = std::make_shared<Connection>(cfd);
        
        std::weak_ptr<TCPServer> weak_this = shared_from_this();
        
        epoll_instance->addFd(cfd, [weak_this](int clientFd){
            if(auto self = weak_this.lock()){
                self->onRead(clientFd);
            }
        }, conn);
    }
}

void TCPServer::startServer(){
    std::weak_ptr<TCPServer> weak_this = shared_from_this();
    
    epoll_instance->addFd(listen_fd, [weak_this](int fd){
        if(auto self = weak_this.lock()){
            self->onAccept(fd);
        }
    });
}

void TCPServer::stopServer(){
    if(listen_fd >= 0){
        epoll_instance->removeFd(listen_fd);
        close(listen_fd);
        listen_fd = -1;
    }
}