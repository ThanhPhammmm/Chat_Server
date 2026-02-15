Improvement:
- User account deletion
- Resend all message to users who disconnected accidently when logging again

BUG:
- ACK is sent for all msgs, dont expect that
- Leave public chat room is now leave chat server == disconnection

Test:
- Check all diagrams
- Resend all message to users who disconnected accidently when logging again

Features:
- Public Chat Room
- Private Chat
- Register/Login/Logout

Summary:
- Updated MessageType enumeration to include new message types and introduced InternalMessageType for internal messages.
- Added BinaryProtocol class for encoding and decoding messages in binary format.
- Refactored TCPServer and Connection classes to handle binary messages, including methods for peeking and extracting messages from the read buffer.
- Modified Client to send and receive messages using the new binary format.
- Updated Responser and MessageAckManager to work with binary messages instead of string-based messages.
- Enhanced message parsing logic in MessageParser to handle binary message extraction and validation.
- Improved logging for message handling and added error handling for invalid message formats.
- Updated various message handlers to accommodate the new binary message structure.