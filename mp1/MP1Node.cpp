#include "MP1Node.h"

/*
 * The simulator's Address class stores an integer node id followed by a
 * short port number in its six-byte addr field.
 */

namespace {
    const int ADDR_LEN = 6;
    const int ENTRY_LEN = sizeof(int) + sizeof(short) + sizeof(long);

    int addressId(const Address &address) {
        int id = 0;
        memcpy(&id, address.addr, sizeof(int));
        return id;
    }

    short addressPort(const Address &address) {
        short port = 0;
        memcpy(&port, address.addr + sizeof(int), sizeof(short));
        return port;
    }

    Address makeAddress(int id, short port) {
        Address address;
        memcpy(address.addr, &id, sizeof(int));
        memcpy(address.addr + sizeof(int), &port, sizeof(short));
        return address;
    }

    bool isSameAddress(const Address &a, const Address &b) {
        return memcmp(a.addr, b.addr, ADDR_LEN) == 0;
    }

    int findMember(vector<MemberListEntry> &list, int id, short port) {
        for (size_t i = 0; i < list.size(); ++i) {
            if (list[i].getid() == id && list[i].getport() == port)
                return static_cast<int>(i);
        }
        return -1;
    }

    void appendEntry(char *&cursor, MemberListEntry &entry) {
        int id = entry.getid();
        short port = entry.getport();
        long heartbeat = entry.getheartbeat();

        memcpy(cursor, &id, sizeof(int));
        cursor += sizeof(int);

        memcpy(cursor, &port, sizeof(short));
        cursor += sizeof(short);

        memcpy(cursor, &heartbeat, sizeof(long));
        cursor += sizeof(long);
    }

    bool validMembershipPayload(int count, int bytes) {
        if (count < 0 || bytes < 0)
            return false;

        if (count > bytes / ENTRY_LEN)
            return false;

        return bytes == count * ENTRY_LEN;
    }
}

/**
 * Constructor
 */
MP1Node::MP1Node(Member *member, Params *params, EmulNet *emul,
                 Log *logger, Address *address) {

    memset(NULLADDR, 0, sizeof(NULLADDR));

    memberNode = member;
    emulNet = emul;
    log = logger;
    par = params;

    if (memberNode != NULL && address != NULL)
        memberNode->addr = *address;
}

MP1Node::~MP1Node() {}

/**
 * Receive network messages and enqueue them.
 */
int MP1Node::recvLoop() {
    if (memberNode == NULL || memberNode->bFailed)
        return false;

    return emulNet->ENrecv(
        &(memberNode->addr),
        enqueueWrapper,
        NULL,
        1,
        &(memberNode->mp1q)
    );
}

int MP1Node::enqueueWrapper(void *env, char *buff, int size) {
    Queue q;
    return q.enqueue((queue<q_elt> *)env, (void *)buff, size);
}

/**
 * Initialize and introduce a node to the group.
 */
void MP1Node::nodeStart(char *servaddrstr, short servport) {
    (void)servaddrstr;
    (void)servport;

    Address joinaddr = getJoinAddress();

    if (initThisNode(&joinaddr) == -1) {
#ifdef DEBUGLOG
        log->LOG(&memberNode->addr, "init_thisnode failed. Exit.");
#endif
        exit(1);
    }

    if (!introduceSelfToGroup(&joinaddr)) {
        finishUpThisNode();
#ifdef DEBUGLOG
        log->LOG(&memberNode->addr,
                 "Unable to join self to group. Exiting.");
#endif
        exit(1);
    }
}

/**
 * Initialize local node state.
 */
int MP1Node::initThisNode(Address *joinaddr) {
    (void)joinaddr;

    if (memberNode == NULL || par == NULL ||
        emulNet == NULL || log == NULL)
        return -1;

    memberNode->bFailed = false;
    memberNode->inited = true;
    memberNode->inGroup = false;

    memberNode->nnb = 0;
    memberNode->heartbeat = 0;

    memberNode->pingCounter = TFAIL;
    memberNode->timeOutCounter = -1;

    initMemberListTable(memberNode);
    removedMembers.clear();

    return 0;
}

/**
 * Node 1 starts the group.
 * Other nodes send JOINREQ to node 1.
 */
int MP1Node::introduceSelfToGroup(Address *joinaddr) {
    if (joinaddr == NULL)
        return 0;

    if (isSameAddress(memberNode->addr, *joinaddr)) {

#ifdef DEBUGLOG
        log->LOG(&memberNode->addr, "Starting up group...");
#endif

        memberNode->inGroup = true;

        int selfId = addressId(memberNode->addr);
        short selfPort = addressPort(memberNode->addr);

        if (findMember(memberNode->memberList,
                       selfId, selfPort) < 0) {

            memberNode->memberList.emplace_back(
                selfId,
                selfPort,
                memberNode->heartbeat,
                par->getcurrtime()
            );
        }

        return 1;
    }

    int messageSize =
        sizeof(MessageHdr) + ADDR_LEN + sizeof(long);

    char *message = (char *)malloc(messageSize);

    if (message == NULL)
        return 0;

    MessageHdr *header = (MessageHdr *)message;
    header->msgType = JOINREQ;

    char *payload = message + sizeof(MessageHdr);

    memcpy(payload, memberNode->addr.addr, ADDR_LEN);

    payload += ADDR_LEN;

    memcpy(payload, &memberNode->heartbeat, sizeof(long));

#ifdef DEBUGLOG
    log->LOG(&memberNode->addr, "Trying to join...");
#endif

    emulNet->ENsend(
        &memberNode->addr,
        joinaddr,
        message,
        messageSize
    );

    free(message);

    return 1;
}

/**
 * Clean up membership state.
 */
int MP1Node::finishUpThisNode() {
    if (memberNode != NULL) {
        memberNode->inGroup = false;
        memberNode->memberList.clear();
        memberNode->nnb = 0;
    }

    removedMembers.clear();

    return 0;
}

/**
 * Application.cpp calls recvLoop() before nodeLoop().
 * Process messages and then perform membership operations.
 */
void MP1Node::nodeLoop() {
    if (memberNode == NULL ||
        !memberNode->inited ||
        memberNode->bFailed)
        return;

    checkMessages();

    if (memberNode->inGroup)
        nodeLoopOps();
}

/**
 * Process and release every queued message buffer.
 */
void MP1Node::checkMessages() {
    if (memberNode == NULL)
        return;

    while (!memberNode->mp1q.empty()) {

        void *buffer = memberNode->mp1q.front().elt;
        int size = memberNode->mp1q.front().size;

        memberNode->mp1q.pop();

        if (buffer != NULL) {
            recvCallBack(
                memberNode,
                (char *)buffer,
                size
            );

            free(buffer);
        }
    }
}

/**
 * Send membership list to one peer.
 */
void MP1Node::sendMembershipList(Address *destination) {
    if (destination == NULL ||
        memberNode == NULL ||
        !memberNode->inGroup ||
        memberNode->bFailed)
        return;

    if (isSameAddress(memberNode->addr, *destination))
        return;

    int count = (int)memberNode->memberList.size();

    int messageSize =
        sizeof(MessageHdr) + sizeof(int) + count * ENTRY_LEN;

    char *message = (char *)malloc(messageSize);

    if (message == NULL)
        return;

    MessageHdr *header = (MessageHdr *)message;
    header->msgType = GOSSIP;

    char *payload = message + sizeof(MessageHdr);

    memcpy(payload, &count, sizeof(int));
    payload += sizeof(int);

    for (size_t i = 0; i < memberNode->memberList.size(); ++i) {
        appendEntry(payload, memberNode->memberList[i]);
    }

    emulNet->ENsend(
        &memberNode->addr,
        destination,
        message,
        messageSize
    );

    free(message);
}

/**
 * Handle JOINREQ, JOINREP, and GOSSIP messages.
 */
bool MP1Node::recvCallBack(void *env, char *data, int size) {
    (void)env;

    if (data == NULL ||
        size < (int)sizeof(MessageHdr))
        return false;

    MessageHdr header;
    memcpy(&header, data, sizeof(MessageHdr));

    char *payload = data + sizeof(MessageHdr);

    int payloadSize =
        size - (int)sizeof(MessageHdr);

    int now = par->getcurrtime();

    /*
     * JOINREQ
     */
    if (header.msgType == JOINREQ) {

        if (payloadSize != ADDR_LEN + (int)sizeof(long))
            return false;

        Address sender;

        memcpy(sender.addr, payload, ADDR_LEN);
        payload += ADDR_LEN;

        long heartbeat = 0;

        memcpy(&heartbeat, payload, sizeof(long));

        int id = addressId(sender);
        short port = addressPort(sender);

        if (id == addressId(memberNode->addr) &&
            port == addressPort(memberNode->addr))
            return true;

        int deadIndex = findMember(
            removedMembers, id, port
        );

        if (deadIndex >= 0) {

            if (heartbeat <=
                removedMembers[deadIndex].getheartbeat())
                return true;

            removedMembers.erase(
                removedMembers.begin() + deadIndex
            );
        }

        int index = findMember(
            memberNode->memberList, id, port
        );

        if (index < 0) {

            memberNode->memberList.emplace_back(
                id, port, heartbeat, now
            );

            Address added = makeAddress(id, port);

            log->logNodeAdd(
                &memberNode->addr,
                &added
            );

        } else if (
            heartbeat >
            memberNode->memberList[index].getheartbeat()
        ) {

            memberNode->memberList[index].setheartbeat(heartbeat);

            memberNode->memberList[index].settimestamp(now);
        }

        // Ensure introducer is in its own membership list.
        int selfId = addressId(memberNode->addr);
        short selfPort = addressPort(memberNode->addr);

        if (findMember(memberNode->memberList,
                       selfId, selfPort) < 0) {

            memberNode->memberList.emplace_back(
                selfId,
                selfPort,
                memberNode->heartbeat,
                now
            );
        }

        // Build JOINREP.
        int count = (int)memberNode->memberList.size();

        int replySize =
            sizeof(MessageHdr) + sizeof(int) + count * ENTRY_LEN;

        char *reply = (char *)malloc(replySize);

        if (reply == NULL)
            return false;

        MessageHdr *replyHeader =
            (MessageHdr *)reply;

        replyHeader->msgType = JOINREP;

        char *out = reply + sizeof(MessageHdr);

        memcpy(out, &count, sizeof(int));
        out += sizeof(int);

        for (size_t i = 0;
             i < memberNode->memberList.size();
             ++i) {

            appendEntry(out, memberNode->memberList[i]);
        }

        emulNet->ENsend(
            &memberNode->addr,
            &sender,
            reply,
            replySize
        );

        free(reply);

        return true;
    }

    /*
     * JOINREP and GOSSIP
     */
    if (header.msgType == JOINREP ||
        header.msgType == GOSSIP) {

        if (payloadSize < (int)sizeof(int))
            return false;

        int count = 0;

        memcpy(&count, payload, sizeof(int));

        payload += sizeof(int);
        payloadSize -= sizeof(int);

        if (!validMembershipPayload(count, payloadSize))
            return false;

        if (header.msgType == GOSSIP &&
            !memberNode->inGroup)
            return false;

        for (int i = 0; i < count; ++i) {

            int id = 0;
            short port = 0;
            long heartbeat = 0;

            memcpy(&id, payload, sizeof(int));
            payload += sizeof(int);

            memcpy(&port, payload, sizeof(short));
            payload += sizeof(short);

            memcpy(&heartbeat, payload, sizeof(long));
            payload += sizeof(long);

            int selfId = addressId(memberNode->addr);
            short selfPort = addressPort(memberNode->addr);

            if (id == selfId && port == selfPort)
                continue;

            // Reject stale messages for removed members.
            int deadIndex = findMember(
                removedMembers, id, port
            );

            if (deadIndex >= 0) {

                if (heartbeat <=
                    removedMembers[deadIndex].getheartbeat())
                    continue;

                removedMembers.erase(
                    removedMembers.begin() + deadIndex
                );
            }

            int index = findMember(
                memberNode->memberList, id, port
            );

            if (index < 0) {

                memberNode->memberList.emplace_back(
                    id, port, heartbeat, now
                );

                Address added = makeAddress(id, port);

                log->logNodeAdd(
                    &memberNode->addr,
                    &added
                );

            } else if (
                heartbeat >
                memberNode->memberList[index].getheartbeat()
            ) {

                memberNode->memberList[index].setheartbeat(heartbeat);

                memberNode->memberList[index].settimestamp(now);
            }

            // Equal or older heartbeat does not refresh timestamp.
        }

        if (header.msgType == JOINREP) {

            int selfId = addressId(memberNode->addr);
            short selfPort = addressPort(memberNode->addr);

            if (findMember(memberNode->memberList,
                           selfId, selfPort) < 0) {

                memberNode->memberList.emplace_back(
                    selfId,
                    selfPort,
                    memberNode->heartbeat,
                    now
                );
            }

            memberNode->inGroup = true;
        }

        return true;
    }

    return false;
}

/**
 * Increment heartbeat, remove timed-out members, and gossip.
 */
void MP1Node::nodeLoopOps() {
    if (memberNode == NULL ||
        !memberNode->inGroup ||
        memberNode->bFailed)
        return;

    int now = par->getcurrtime();

    int selfId = addressId(memberNode->addr);
    short selfPort = addressPort(memberNode->addr);

    // Update own heartbeat.
    ++memberNode->heartbeat;

    int selfIndex = findMember(
        memberNode->memberList,
        selfId,
        selfPort
    );

    if (selfIndex < 0) {

        memberNode->memberList.emplace_back(
            selfId,
            selfPort,
            memberNode->heartbeat,
            now
        );

    } else {

        memberNode->memberList[selfIndex].setheartbeat(
            memberNode->heartbeat
        );

        memberNode->memberList[selfIndex].settimestamp(now);
    }

    // Remove members after TREMOVE.
    // Keep their last heartbeat as a tombstone.
    for (size_t i = 0;
         i < memberNode->memberList.size();) {

        MemberListEntry &entry =
            memberNode->memberList[i];

        if (entry.getid() == selfId &&
            entry.getport() == selfPort) {
            ++i;
            continue;
        }

        long age =
            (long)now - entry.gettimestamp();

        if (age >= TREMOVE) {

            MemberListEntry tombstone(entry);

            int oldTombstone = findMember(
                removedMembers,
                entry.getid(),
                entry.getport()
            );

            if (oldTombstone < 0) {

                removedMembers.push_back(tombstone);

            } else if (
                tombstone.getheartbeat() >
                removedMembers[oldTombstone].getheartbeat()
            ) {

                removedMembers[oldTombstone] = tombstone;
            }

            Address removed = makeAddress(
                entry.getid(),
                entry.getport()
            );

            log->logNodeRemove(
                &memberNode->addr,
                &removed
            );

            memberNode->memberList.erase(
                memberNode->memberList.begin() + i
            );

            continue;
        }

        ++i;
    }

    // Gossip to peers that have not reached TFAIL.
    for (size_t i = 0;
         i < memberNode->memberList.size();
         ++i) {

        MemberListEntry &entry =
            memberNode->memberList[i];

        if (entry.getid() == selfId &&
            entry.getport() == selfPort)
            continue;

        long age =
            (long)now - entry.gettimestamp();

        if (age >= TFAIL)
            continue;

        Address destination = makeAddress(
            entry.getid(),
            entry.getport()
        );

        sendMembershipList(&destination);
    }
}

/**
 * Check whether an address is NULL.
 */
int MP1Node::isNullAddress(Address *addr) {
    return addr != NULL &&
        memcmp(addr->addr, NULLADDR, ADDR_LEN) == 0;
}

/**
 * Coordinator address: node id 1, port 0.
 */
Address MP1Node::getJoinAddress() {
    Address joinaddr;
    joinaddr.init();

    int id = 1;
    short port = 0;

    memcpy(joinaddr.addr, &id, sizeof(int));

    memcpy(
        joinaddr.addr + sizeof(int),
        &port,
        sizeof(short)
    );

    return joinaddr;
}

/**
 * Initialize membership list.
 */
void MP1Node::initMemberListTable(Member *member) {
    if (member != NULL)
        member->memberList.clear();
}

/**
 * Print an address.
 */
void MP1Node::printAddress(Address *addr) {
    if (addr == NULL)
        return;

    printf("%d.%d.%d.%d:%d\n",
           addr->addr[0],
           addr->addr[1],
           addr->addr[2],
           addr->addr[3],
           *(short *)&addr->addr[4]);
}