#include "ChatControllerThread.h"
#include "Logger.h"
#include "UserManager.h"
#include "MessageUtils.h"
#include "MessageAckManager.h"

ChatControllerThread::ChatControllerThread(std::shared_ptr<MessageQueue<Message>> incoming_queue, 
                                           std::shared_ptr<MessageQueue<HandlerResponsePtr>> response_queue,
                                           EpollInstancePtr epoll_instance)
    : incoming_queue(incoming_queue),
      response_queue(response_queue),
      epoll_instance(epoll_instance) {}

void ChatControllerThread::registerHandlerQueue(CommandType type, std::shared_ptr<MessageQueue<HandlerRequestPtr>> queue){
    handler_queues[type] = queue;
}

void ChatControllerThread::start(){
    running.store(true);
    worker_thread = std::thread([this]() { run(); });
}   

void ChatControllerThread::stop(){
    running.store(false);
    if(incoming_queue){
        incoming_queue->stop();
    }
    for(auto& pair : handler_queues){
        pair.second->stop();
    }
    if(worker_thread.joinable()){
        worker_thread.join();
    }
}

void ChatControllerThread::run(){
    CommandParser parser;
    while(running.load()){
        auto msg_opt = incoming_queue->pop(100);        
        if(!msg_opt.has_value()){
            if(!running.load()){
                break;
            }
            continue;
        }

        auto msg = msg_opt.value();
        switch(msg.type){
            case InternalMessageType::INCOMING_MESSAGE:
                if(running.load()){
                    routeMessage(std::get<IncomingMessage>(msg.payload), parser);
                }
                break;
                
            default:
                LOG_WARNING_STREAM("[Router] Unknown message type: " << static_cast<int>(msg.type));
                break;
        }
    }
}

void ChatControllerThread::routeMessage(IncomingMessage& incoming, CommandParser& parser){
    if(!incoming.connection){
        LOG_WARNING("[Router] Received message with null connection");
        return;
    }
    
    if(incoming.connection->isClosed()){
        LOG_DEBUG_STREAM("[Router] Connection already closed for fd=" << incoming.fd);
        return;
    }

    // PARSE BINARY PROTOCOL
    // Format: [LENGTH(4)][MSG_ID(14)][TYPE(1)][CONTENT(N)]
    
    const auto& binary_data = incoming.binary_data;
    
    if(binary_data.size() < BinaryProtocol::HEADER_SIZE){
        LOG_ERROR_STREAM("[Router] Binary message too small: " << binary_data.size() << " bytes");
        return;
    }
    
    // Extract LENGTH
    uint32_t length_network;
    std::memcpy(&length_network, binary_data.data(), BinaryProtocol::LENGTH_SIZE);
    uint32_t total_length = ntohl(length_network);
    
    // Validate
    if(binary_data.size() != BinaryProtocol::LENGTH_SIZE + total_length){
        LOG_ERROR_STREAM("[Router] Binary message size mismatch: expected=" << (BinaryProtocol::LENGTH_SIZE + total_length) << " actual=" << binary_data.size());
        return;
    }
    
    // Extract MSG_ID (14 bytes)
    size_t msg_id_offset = BinaryProtocol::LENGTH_SIZE;
    std::string msg_id(reinterpret_cast<const char*>(binary_data.data() + msg_id_offset),BinaryProtocol::MSG_ID_SIZE);
    
    // Extract TYPE (1 byte)
    size_t type_offset = msg_id_offset + BinaryProtocol::MSG_ID_SIZE;
    uint8_t type_byte = binary_data[type_offset];
    MessageType msg_type = static_cast<MessageType>(type_byte);
    
    // Extract CONTENT
    size_t content_offset = type_offset + BinaryProtocol::TYPE_SIZE;
    size_t content_length = total_length - BinaryProtocol::MSG_ID_SIZE - BinaryProtocol::TYPE_SIZE;
    std::string content(reinterpret_cast<const char*>(binary_data.data() + content_offset),content_length);
    
    LOG_DEBUG_STREAM("[Router] Parsed binary: MSG_ID=" << msg_id << " TYPE=" << BinaryProtocol::typeToString(msg_type)<< " CONTENT_LEN=" << content_length);
    
    // Handle different message types
    if(msg_type == MessageType::ACK){
        if(BinaryProtocol::isValidMsgId(msg_id)){
            MessageAckManager::getInstance().acknowledgeMessage(msg_id);
            LOG_DEBUG_STREAM("[ACK] Received ACK for " << msg_id << " from fd=" << incoming.fd);
        } 
        else{
            LOG_WARNING_STREAM("[ACK] Invalid MSG_ID in ACK: " << msg_id);
        }
        return;
    }
    
    if(msg_type != MessageType::COMMAND){
        LOG_WARNING_STREAM("[Router] Unexpected message type " << static_cast<int>(msg_type) << " from fd=" << incoming.fd);
        return;
    }
    
    // Parse COMMAND from content
    auto cmd = parser.parse(content, incoming, epoll_instance);
    LOG_DEBUG_STREAM("[Router] Command type: " << static_cast<int>(cmd->type));

    if(!cmd){
        LOG_ERROR("[Router] Parser returned null command");
        return;
    }

    auto it = handler_queues.find(cmd->type);
    if(it == handler_queues.end()){
        LOG_WARNING_STREAM("[Router] Unknown command type: " << static_cast<int>(cmd->type) << " from fd=" << incoming.fd);
        
        if(cmd->type == CommandType::UNKNOWN && incoming.connection && !incoming.connection->isClosed()){
            std::string error_msg = "Error: Unknown command. Available commands:\n"
                                    "  /register <username> <password>  - Register new account\n"
                                    "  /login <username> <password>     - Login with username\n"
                                    "  /logout                          - Logout\n"
                                    "  /join_public_chat_room           - Join public chat\n"
                                    "  /leave_public_chat_room          - Leave public chat room\n"
                                    "  /list_online_users               - List all logged in users\n"
                                    "  /private_chat <user> <msg>       - Send private message\n"
                                    "  <message>                        - Send to public chat (must join first)";
            
            auto resp = std::make_shared<HandlerResponse>();
            resp->connection = incoming.connection;
            resp->response_message = error_msg;
            resp->fd = incoming.fd;
            resp->destination = ResponseDestination::BACK_TO_CLIENT;
            resp->exclude_fd = -1;
            resp->user_destination = -1;
            
            if(response_queue){
                response_queue->push(resp);
                LOG_DEBUG_STREAM("[Router] Sent unknown command error to fd=" << incoming.fd);
            }
        }
        return;
    }
    
    auto req = std::make_shared<HandlerRequest>();
    req->connection = incoming.connection;
    req->command = std::move(cmd);
    req->fd = incoming.fd;

    if(req->command->type == CommandType::PRIVATE_CHAT && (req->command->args).size() > 1){
        auto& userMgr = UserManager::getInstance();
        auto target_fd = userMgr.getFd(req->command->args[0]);
        if(target_fd.has_value()){
            req->user_destination = target_fd.value();
        } 
        else req->user_destination = -1;

        LOG_DEBUG_STREAM("[Router] Routing private message to user " << req->command->args[0] << " with fd=" << req->user_destination);
    }
    else{
        req->user_destination = -1;
    }
    it->second->push(req);
    
    LOG_DEBUG_STREAM("[Router] Routed message of " << req->fd << " to handler for type " << static_cast<int>(req->command->type));
}