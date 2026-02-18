#include <sstream>
#include <iomanip>
#include "Responser.h"
#include "MessageAckManager.h"
#include "Logger.h"
#include "Message.h"
#include "MessageUtils.h"

MessageAckManager::MessageAckManager() {}

MessageAckManager::~MessageAckManager(){}

MessageAckManager& MessageAckManager::getInstance(){
    static MessageAckManager instance;
    return instance;
}

void MessageAckManager::setDatabaseThread(DataBaseThreadPtr thread){
    db_thread = thread;
    LOG_INFO("MessageAckManager: Database thread set");
}

std::string MessageAckManager::generateMessageId(){
    uint64_t id = message_id_counter.fetch_add(1);
    std::ostringstream oss;
    oss << "MSG_" << std::setfill('0') << std::setw(10) << id;
    return oss.str();
}

void MessageAckManager::incrementFailureCount(){
    int count = db_failure_count.fetch_add(1) + 1;
    if(count >= DB_FAILURE_THRESHOLD){
        db_available.store(false);
        LOG_ERROR_STREAM("[ACK] Database marked unavailable after " << count << " failures");
        
        std::thread([this](){
            std::this_thread::sleep_for(std::chrono::minutes(1));
            LOG_INFO("[ACK] Attempting database recovery");
            db_failure_count.store(0);
            db_available.store(true);
        }).detach();
    }
}

void MessageAckManager::resetFailureCount(){
    db_failure_count.store(0);
    if(!db_available.load()) {
        LOG_INFO("[ACK] Database recovered");
        db_available.store(true);
    }
}

void MessageAckManager::addPendingMessage(const std::string& msg_id, HandlerResponsePtr response, ConnectionPtr conn,int sender_id,int receiver_id, const std::string& message_content){
    std::lock_guard<std::mutex> lock(pending_mutex);
    
    PendingMessage pending;
    pending.message_id = msg_id;
    pending.responser = response;
    pending.connection = conn;
    pending.send_time = std::chrono::system_clock::now();
    pending.retry_count = 0;
    pending.sender_id = sender_id;
    pending.receiver_id = receiver_id;
    pending.message_content = message_content;

    pending_messages[msg_id] = pending;
    
    persistPendingMessage(pending);
    
    LOG_DEBUG_STREAM("[ACK] Added pending message: " << msg_id << " from user_id=" << sender_id << " to user_id=" << receiver_id);
}

void MessageAckManager::acknowledgeMessage(const std::string& msg_id){
    std::lock_guard<std::mutex> lock(pending_mutex);
    
    auto it = pending_messages.find(msg_id);
    if(it != pending_messages.end()){
        LOG_DEBUG_STREAM("[ACK] Acknowledged message: " << msg_id);
        updateMessageStatusInDB(msg_id, "acknowledged");
        pending_messages.erase(it);
        //removeMessageFromDB(msg_id);
    }
}

void MessageAckManager::resendMessage(const PendingMessage& msg){
    if(!msg.connection || msg.connection->isClosed()){
        LOG_WARNING_STREAM("[ACK] Cannot resend to closed connection, sender_id=" << msg.sender_id << " receiver_id=" << msg.receiver_id);
        
        updateMessageStatusInDB(msg.message_id, "pending");
        return;
    }
    
    if(!msg.responser){
        LOG_ERROR_STREAM("[ACK] Cannot resend - null response for " << msg.message_id);
        updateMessageStatusInDB(msg.message_id, "pending");
        return;
    }
    
    MessageType msg_type = (msg.responser->destination == ResponseDestination::DIRECT_TO_CLIENT) ? MessageType::PRIVATE_MESSAGE : MessageType::RESPONSE;
    
    std::string binary_msg = BinaryProtocol::encodeString(msg.message_id, msg_type, msg.message_content);

    int target_fd = (msg.responser->destination == ResponseDestination::DIRECT_TO_CLIENT) ? msg.responser->user_destination : msg.responser->fd;
    
    if(target_fd < 0){
        LOG_ERROR_STREAM("[ACK] Invalid target_fd for resend: " << msg.message_id);
        updateMessageStatusInDB(msg.message_id, "pending");
        return;
    }
    
    const char* data = binary_msg.data();
    size_t remaining = binary_msg.size();
    size_t total_sent = 0;

    int send_attempts = 0;
    const int MAX_SEND_ATTEMPTS = 10;

    while(remaining > 0 && send_attempts < MAX_SEND_ATTEMPTS ){
        ssize_t sent = send(target_fd, data + total_sent, remaining, MSG_NOSIGNAL | MSG_DONTWAIT);
        
        if(sent < 0){
            if(errno == EAGAIN || errno == EWOULDBLOCK){
                send_attempts++;
                if(send_attempts >= MAX_SEND_ATTEMPTS){
                    LOG_ERROR_STREAM("[ACK] Resend blocked after " << MAX_SEND_ATTEMPTS << " attempts for " << msg.message_id);
                    updateMessageStatusInDB(msg.message_id, "pending");
                    return;
                }
                usleep(100);
                continue;
            }
            
            LOG_ERROR_STREAM("[ACK] Resend failed for " << msg.message_id << " to fd=" << target_fd << ": " << strerror(errno));
            updateMessageStatusInDB(msg.message_id, "pending");
            return;
        }

        total_sent += sent;
        remaining -= sent;
        send_attempts = 0;
    }
    
    if(remaining > 0){
        LOG_ERROR_STREAM("[ACK] Partial resend for " << msg.message_id << ", sent=" << total_sent << "/" << binary_msg.size());
        updateMessageStatusInDB(msg.message_id, "pending");
        return;
    }

    LOG_INFO_STREAM("[ACK] Resent message " << msg.message_id << " to fd=" << target_fd << " (retry " << msg.retry_count + 1 << ")");
    
    if(db_thread){
        auto req = std::make_shared<DBRequest>();
        req->type = DBOperationType::UPDATE_MESSAGE_STATUS;
        req->message_id = msg.message_id;
        req->status = "sent";
        db_thread->submitRequest(req);
    }
}

void MessageAckManager::checkTimeouts(){
    std::vector<std::string> to_retry;
    std::vector<std::string> to_fail;
    
    {
        std::lock_guard<std::mutex> lock(pending_mutex);
        auto now = std::chrono::system_clock::now();
        
        for(const auto& [msg_id, pending] : pending_messages){
            auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - pending.send_time).count();
            
            if(elapsed >= ACK_TIMEOUT_MS){
                if(pending.retry_count >= pending.max_retries){
                    to_fail.push_back(msg_id);
                } 
                else{
                    to_retry.push_back(msg_id);
                }
            }
        }
    }
    
    for(const auto& msg_id : to_retry){
        std::lock_guard<std::mutex> lock(pending_mutex);
        auto it = pending_messages.find(msg_id);
        if(it != pending_messages.end()){
            it->second.retry_count++;
            it->second.send_time = std::chrono::system_clock::now();
            resendMessage(it->second);
        }
    }
    
    {
        std::lock_guard<std::mutex> lock(pending_mutex);
        for(const auto& msg_id : to_fail){
            LOG_WARNING_STREAM("[ACK] Message " << msg_id << " failed after max retries");
            updateMessageStatusInDB(msg_id, "failed");
            pending_messages.erase(msg_id);
        }
    }
}

void MessageAckManager::persistPendingMessage(const PendingMessage& msg){
    if(!db_available.load()) {
        LOG_WARNING("[ACK] Database unavailable, skipping persistence");
        return;
    }

    if(!db_thread){
        LOG_WARNING("[ACK] Cannot persist message - database thread not set");
        incrementFailureCount();
        return;
    }
    
    auto req = std::make_shared<DBRequest>();
    req->type = DBOperationType::ADD_PENDING_MESSAGE;
    req->message_id = msg.message_id;
    req->sender_id = msg.sender_id;
    req->receiver_id = msg.receiver_id;
    req->message_content = msg.message_content;

    // Capture msg_id by value to avoid dangling reference
    std::string msg_id_copy = msg.message_id;
    req->callback = [this, msg_id_copy](bool success, std::string& result){
            if(success){
                LOG_DEBUG_STREAM("[ACK] Persisted message to DB: " << msg_id_copy);
                resetFailureCount();
            }
        else{
            LOG_ERROR_STREAM("[ACK] Failed to persist message: " << msg_id_copy << " - " << result);
            incrementFailureCount();
        }
    };
    
    db_thread->submitRequest(req);
}

void MessageAckManager::updateMessageStatusInDB(const std::string& msg_id, const std::string& status){
    if(!db_thread){
        return;
    }
    
    auto req = std::make_shared<DBRequest>();
    req->type = DBOperationType::UPDATE_MESSAGE_STATUS;
    req->message_id = msg_id;
    req->status = status;

    std::string msg_id_copy = msg_id;
    std::string status_copy = status;
    req->callback = [msg_id_copy, status_copy](bool success, std::string& result){
        if(success){
            LOG_DEBUG_STREAM("[ACK] Updated message " << msg_id_copy << " status to: " << status_copy);
        }
        else{
            LOG_ERROR_STREAM("[ACK] Failed to update status: " << result);
        }
    };
    
    db_thread->submitRequest(req);
}

void MessageAckManager::removeMessageFromDB(const std::string& msg_id){
    if(!db_thread){
        return;
    }
    
    auto req = std::make_shared<DBRequest>();
    req->type = DBOperationType::DELETE_PENDING_MESSAGE;
    req->message_id = msg_id;

    std::string msg_id_copy = msg_id;
    req->callback = [msg_id_copy](bool success, std::string& result){
        if(success){
            LOG_DEBUG_STREAM("[ACK] Removed message from DB: " << msg_id_copy);
        }
        else{
            LOG_ERROR_STREAM("[ACK] Failed to remove from DB: " << result);
        }
    };
    
    db_thread->submitRequest(req);
}

// void MessageAckManager::loadPendingMessagesFromDB(){
//     if(!db_thread){
//         LOG_WARNING("[ACK] Cannot load pending messages - database thread not set");
//         return;
//     }
    
//     LOG_INFO("[ACK] Loading pending messages from database...");
    
//     auto req = std::make_shared<DBRequest>();
//     req->type = DBOperationType::GET_PENDING_MESSAGES;
//     req->callback = [this](bool success, std::string& result){
//         if(success){
//             LOG_INFO_STREAM("[ACK] " << result);
//             // Note: Actual restoration of PendingMessage objects would require
//             // mapping user IDs back to current connections, which may not exist yet
//             // This is mainly for auditing/cleanup of stale messages
//         }
//         else{
//             LOG_ERROR_STREAM("[ACK] Failed to load pending messages: " << result);
//         }
//     };
    
//     db_thread->submitRequest(req);
// }

void MessageAckManager::sendPendingMessagesToUser(int user_id, int fd, ConnectionPtr conn){
    if(!db_thread){
        LOG_WARNING("[ACK] Cannot send pending messages - database thread not set");
        return;
    }
    
    if(!conn || conn->isClosed() || fd < 0){
        LOG_WARNING_STREAM("[ACK] Invalid connection for user_id=" << user_id);
        return;
    }
    
    LOG_INFO_STREAM("[ACK] Checking pending messages for user_id=" << user_id << " fd=" << fd);
    
    auto req = std::make_shared<DBRequest>();
    req->type = DBOperationType::GET_PENDING_MESSAGES_FOR_USER;
    req->user_id = user_id;
    
    std::weak_ptr<Connection> conn_weak = conn;
    std::weak_ptr<DataBaseThread> db_weak = db_thread;
    std::weak_ptr<DBRequest> req_weak = req;

    req->callback = [this, user_id, fd, conn_weak, db_weak, req_weak](bool success, std::string& result_str){
        auto conn = conn_weak.lock();
        auto db = db_weak.lock();
        auto req = req_weak.lock();
        
        if(!conn || !db || !req) {
            LOG_WARNING_STREAM("[ACK] Connection, DB thread, or DB request destroyed during callback for user_id=" << user_id);
            return;
        }

        if(!success){
            LOG_ERROR_STREAM("[ACK] Failed to get pending messages for user_id=" << user_id << ": " << result_str);
            return;
        }
        
        const auto& pending_msgs = req->pending_messages;
        
        if(pending_msgs.empty()){
            LOG_DEBUG_STREAM("[ACK] No pending messages for user_id=" << user_id);
            return;
        }
        
        LOG_INFO_STREAM("[ACK] Sending " << pending_msgs.size() << " pending messages to user_id=" << user_id);
        
        int sent_count = 0;
        int failed_count = 0;
        
        for(const auto& msg_rec : pending_msgs){
            std::string binary_msg = BinaryProtocol::encodeString(msg_rec.message_id, MessageType::PRIVATE_MESSAGE, msg_rec.message_content);

            const char* data = binary_msg.data();
            size_t remaining = binary_msg.size();
            size_t total_sent = 0;
            
            bool send_success = true;
            int attempts = 0;
            const int MAX_ATTEMPTS = 10;
            
            while(remaining > 0 && attempts < MAX_ATTEMPTS){
                ssize_t sent = send(fd, data + total_sent, remaining, MSG_NOSIGNAL | MSG_DONTWAIT);
                
                if(sent < 0){
                    if(errno == EAGAIN || errno == EWOULDBLOCK){
                        attempts++;
                        usleep(1000);  // Wait 1ms
                        continue;
                    }
                    
                    LOG_ERROR_STREAM("[ACK] Failed to send pending message " << msg_rec.message_id << " to fd=" << fd << ": " << strerror(errno));
                    send_success = false;
                    failed_count++;
                    break;
                }
                
                total_sent += sent;
                remaining -= sent;
                attempts = 0;
            }
            
            if(remaining > 0){
                LOG_ERROR_STREAM("[ACK] Partial send of pending message " << msg_rec.message_id << ", sent=" << total_sent << "/" << binary_msg.size());
                send_success = false;
                failed_count++;
            }
            
            if(send_success){
                sent_count++;
                LOG_DEBUG_STREAM("[ACK] Sent pending message " << msg_rec.message_id << " to user_id=" << user_id);
                
                std::lock_guard<std::mutex> lock(pending_mutex);
                PendingMessage pending;
                pending.message_id = msg_rec.message_id;
                pending.connection = conn;
                pending.send_time = std::chrono::system_clock::now();
                pending.retry_count = msg_rec.retry_count;
                pending.sender_id = msg_rec.sender_id;
                pending.receiver_id = msg_rec.receiver_id;
                pending.message_content = msg_rec.message_content;
                pending_messages[msg_rec.message_id] = pending;
                
                updateMessageStatusInDB(msg_rec.message_id, "sent");
            }
        }
        
        LOG_INFO_STREAM("[ACK] Delivered " << sent_count << " pending messages to user_id=" << user_id << ", failed=" << failed_count);
    };
    db_thread->submitRequest(req);
}