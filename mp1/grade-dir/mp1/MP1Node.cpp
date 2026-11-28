/**********************************
 * FILE NAME: MP1Node.cpp
 *
 * DESCRIPTION: Membership protocol run by this Node.
 * 				Definition of MP1Node class functions.
 **********************************/

#include "MP1Node.h"

/*
 * Note: You can change/add any functions in MP1Node.{h,cpp}
 */

/**
 * Overloaded Constructor of the MP1Node class
 * You can add new members to the class if you think it
 * is necessary for your logic to work
 */
MP1Node::MP1Node(Member *member, Params *params, EmulNet *emul, Log *log, Address *address) {
	for( int i = 0; i < 6; i++ ) {
		NULLADDR[i] = 0;
	}
	this->memberNode = member;
	this->emulNet = emul;
	this->log = log;
	this->par = params;
	this->memberNode->addr = *address;
}

/**
 * Destructor of the MP1Node class
 */
MP1Node::~MP1Node() {}

/**
 * FUNCTION NAME: recvLoop
 *
 * DESCRIPTION: This function receives message from the network and pushes into the queue
 * 				This function is called by a node to receive messages currently waiting for it
 */
int MP1Node::recvLoop() {
    if ( memberNode->bFailed ) {
    	return false;
    }
    else {
    	return emulNet->ENrecv(&(memberNode->addr), enqueueWrapper, NULL, 1, &(memberNode->mp1q));
    }
}

/**
 * FUNCTION NAME: enqueueWrapper
 *
 * DESCRIPTION: Enqueue the message from Emulnet into the queue
 */
int MP1Node::enqueueWrapper(void *env, char *buff, int size) {
	Queue q;
	return q.enqueue((queue<q_elt> *)env, (void *)buff, size);
}

/**
 * FUNCTION NAME: nodeStart
 *
 * DESCRIPTION: This function bootstraps the node
 * 				All initializations routines for a member.
 * 				Called by the application layer.
 */
void MP1Node::nodeStart(char *servaddrstr, short servport) {
    Address joinaddr;
    joinaddr = getJoinAddress();

    // Self booting routines
    if( initThisNode(&joinaddr) == -1 ) {
#ifdef DEBUGLOG
        log->LOG(&memberNode->addr, "init_thisnode failed. Exit.");
#endif
        exit(1);
    }

    if( !introduceSelfToGroup(&joinaddr) ) {
        finishUpThisNode();
#ifdef DEBUGLOG
        log->LOG(&memberNode->addr, "Unable to join self to group. Exiting.");
#endif
        exit(1);
    }

    return;
}

/**
 * FUNCTION NAME: initThisNode
 *
 * DESCRIPTION: Find out who I am and start up
 */
int MP1Node::initThisNode(Address *joinaddr) {
	/*
	 * This function is partially implemented and may require changes
	 */
	int id = *(int*)(&memberNode->addr.addr);
	int port = *(short*)(&memberNode->addr.addr[4]);

	memberNode->bFailed = false;
	memberNode->inited = true;
	memberNode->inGroup = false;
    // node is up!
	memberNode->nnb = 0;
	memberNode->heartbeat = 0;
	memberNode->pingCounter = TFAIL;
	memberNode->timeOutCounter = -1;
    initMemberListTable(memberNode);

    return 0;
}

/**
 * FUNCTION NAME: introduceSelfToGroup
 *
 * DESCRIPTION: Join the distributed system
 */
int MP1Node::introduceSelfToGroup(Address *joinaddr) {
	MessageHdr *msg;
#ifdef DEBUGLOG
    static char s[1024];
#endif

    if ( 0 == memcmp((char *)&(memberNode->addr.addr), (char *)&(joinaddr->addr), sizeof(memberNode->addr.addr))) {
        // I am the group booter (first process to join the group). Boot up the group
#ifdef DEBUGLOG
        log->LOG(&memberNode->addr, "Starting up group...");
#endif
        memberNode->inGroup = true;
    }
    else {
        size_t msgsize = sizeof(MessageHdr) + sizeof(memberNode->addr.addr) + sizeof(long);
        msg = (MessageHdr *) malloc(msgsize * sizeof(char));

        // create JOINREQ message: format of data is {struct Address myaddr}
        msg->msgType = JOINREQ;
        char *payload = (char *)msg + sizeof(MessageHdr);

        memcpy(payload, memberNode->addr.addr, sizeof(memberNode->addr.addr));

        memcpy(payload + sizeof(memberNode->addr.addr),
            &memberNode->heartbeat, sizeof(long));

#ifdef DEBUGLOG
        sprintf(s, "Trying to join...");
        log->LOG(&memberNode->addr, s);
#endif

        // send JOINREQ message to introducer member
        emulNet->ENsend(&memberNode->addr, joinaddr, (char *)msg, msgsize);

        free(msg);
    }

    return 1;

}

/**
 * FUNCTION NAME: finishUpThisNode
 *
 * DESCRIPTION: Wind up this node and clean up state
 */
int MP1Node::finishUpThisNode() {
    memberNode->inGroup = false;
    memberNode->memberList.clear();
    memberNode->nnb = 0;
    return 0;
}

/**
 * FUNCTION NAME: nodeLoop
 *
 * DESCRIPTION: Executed periodically at each member
 * 				Check your messages in queue and perform membership protocol duties
 */
void MP1Node::nodeLoop() {
    if (memberNode->bFailed) {
    	return;
    }

    // Check my messages
    checkMessages();

    // Wait until you're in the group...
    if( !memberNode->inGroup ) {
    	return;
    }

    // ...then jump in and share your responsibilites!
    nodeLoopOps();

    return;
}

/**
 * FUNCTION NAME: checkMessages
 *
 * DESCRIPTION: Check messages in the queue and call the respective message handler
 */
void MP1Node::checkMessages() {
    void *ptr;
    int size;

    // Pop waiting messages from memberNode's mp1q
    while ( !memberNode->mp1q.empty() ) {
    	ptr = memberNode->mp1q.front().elt;
    	size = memberNode->mp1q.front().size;
    	memberNode->mp1q.pop();
    	recvCallBack((void *)memberNode, (char *)ptr, size);
    }
    return;
}

/**
 * FUNCTION NAME: recvCallBack
 *
 * DESCRIPTION: Message handler for different message types
 */

bool MP1Node::recvCallBack(void *env, char *data, int size) {

    if (data == NULL || size < (int)sizeof(MessageHdr))
        return false;

    MessageHdr *msg = (MessageHdr *)data;
    char *payload = data + sizeof(MessageHdr);
    int payloadSize = size - sizeof(MessageHdr);

    if (msg->msgType == JOINREQ) {

        if (payloadSize < (int)(6 + sizeof(long)))
            return false;

        Address sender;
        memcpy(sender.addr, payload, 6);

        long heartbeat;
        memcpy(&heartbeat, payload + 6, sizeof(long));

        int id;
        short port;
        memcpy(&id, sender.addr, sizeof(int));
        memcpy(&port, sender.addr + 4, sizeof(short));

        // Add or update the joining member
        bool found = false;

        for (auto &entry : memberNode->memberList) {
            if (entry.getid() == id && entry.getport() == port) {
                if (heartbeat > entry.getheartbeat()) {
                    entry.setheartbeat(heartbeat);
                    entry.settimestamp(par->getcurrtime());
                }
                found = true;
                break;
            }
        }

        if (!found) {
            memberNode->memberList.emplace_back(
                id, port, heartbeat, par->getcurrtime()
            );
        }

        // Ensure my own entry is present
        int selfId;
        short selfPort;
        memcpy(&selfId, memberNode->addr.addr, sizeof(int));
        memcpy(&selfPort, memberNode->addr.addr + 4, sizeof(short));

        bool selfFound = false;

        for (auto &entry : memberNode->memberList) {
            if (entry.getid() == selfId &&
                entry.getport() == selfPort) {
                selfFound = true;
                break;
            }
        }

        if (!selfFound) {
            memberNode->memberList.emplace_back(
                selfId, selfPort, memberNode->heartbeat,
                par->getcurrtime()
            );
        }

        // Build JOINREP containing the membership list
        int count = (int)memberNode->memberList.size();

        int replySize = sizeof(MessageHdr) + sizeof(int) +
            count * (sizeof(int) + sizeof(short) + sizeof(long));

        char *reply = (char *)malloc(replySize);

        if (reply == NULL)
            return false;

        MessageHdr *replyHdr = (MessageHdr *)reply;
        replyHdr->msgType = JOINREP;

        char *replyPayload = reply + sizeof(MessageHdr);

        memcpy(replyPayload, &count, sizeof(int));
        replyPayload += sizeof(int);

        for (auto &entry : memberNode->memberList) {

            int entryId = entry.getid();
            short entryPort = entry.getport();
            long entryHeartbeat = entry.getheartbeat();

            memcpy(replyPayload, &entryId, sizeof(int));
            replyPayload += sizeof(int);

            memcpy(replyPayload, &entryPort, sizeof(short));
            replyPayload += sizeof(short);

            memcpy(replyPayload, &entryHeartbeat, sizeof(long));
            replyPayload += sizeof(long);
        }

        emulNet->ENsend(
            &memberNode->addr, &sender, reply, replySize
        );

        free(reply);

        memberNode->inGroup = true;
        return true;
    }

    else if (msg->msgType == JOINREP) {

        if (payloadSize < (int)sizeof(int))
            return false;

        int count;
        memcpy(&count, payload, sizeof(int));

        payload += sizeof(int);
        payloadSize -= sizeof(int);

        int entrySize = sizeof(int) + sizeof(short) + sizeof(long);

        if (count < 0 || payloadSize < count * entrySize)
            return false;

        for (int i = 0; i < count; i++) {

            int id;
            short port;
            long heartbeat;

            memcpy(&id, payload, sizeof(int));
            payload += sizeof(int);

            memcpy(&port, payload, sizeof(short));
            payload += sizeof(short);

            memcpy(&heartbeat, payload, sizeof(long));
            payload += sizeof(long);

            bool found = false;

            for (auto &entry : memberNode->memberList) {

                if (entry.getid() == id &&
                    entry.getport() == port) {

                    if (heartbeat > entry.getheartbeat()) {
                        entry.setheartbeat(heartbeat);
                        entry.settimestamp(par->getcurrtime());
                    }

                    found = true;
                    break;
                }
            }

            if (!found) {
                memberNode->memberList.emplace_back(
                    id, port, heartbeat, par->getcurrtime()
                );
            }
        }

        memberNode->inGroup = true;
        return true;
    }

    return false;
}


/**
 * FUNCTION NAME: nodeLoopOps
 *
 * DESCRIPTION: Check if any node hasn't responded within a timeout period and then delete
 * 				the nodes
 * 				Propagate your membership list
 */

void MP1Node::nodeLoopOps() {

    int currentTime = par->getcurrtime();

    // Increment own heartbeat
    memberNode->heartbeat++;

    int selfId;
    short selfPort;

    memcpy(&selfId, memberNode->addr.addr, sizeof(int));
    memcpy(&selfPort, memberNode->addr.addr + 4, sizeof(short));

    // Update own membership entry
    bool selfFound = false;

    for (auto &entry : memberNode->memberList) {

        if (entry.getid() == selfId &&
            entry.getport() == selfPort) {

            entry.setheartbeat(memberNode->heartbeat);
            entry.settimestamp(currentTime);
            selfFound = true;
            break;
        }
    }

    if (!selfFound) {
        memberNode->memberList.emplace_back(
            selfId, selfPort, memberNode->heartbeat, currentTime
        );
    }

    // Failure detection and membership dissemination
    // should be implemented and verified against the
    // simulator's expected failure-state handling.
}


/**
 * FUNCTION NAME: isNullAddress
 *
 * DESCRIPTION: Function checks if the address is NULL
 */
int MP1Node::isNullAddress(Address *addr) {
	return (memcmp(addr->addr, NULLADDR, 6) == 0 ? 1 : 0);
}

/**
 * FUNCTION NAME: getJoinAddress
 *
 * DESCRIPTION: Returns the Address of the coordinator
 */
Address MP1Node::getJoinAddress() {
    Address joinaddr;

    memset(&joinaddr, 0, sizeof(Address));
    *(int *)(&joinaddr.addr) = 1;
    *(short *)(&joinaddr.addr[4]) = 0;

    return joinaddr;
}

/**
 * FUNCTION NAME: initMemberListTable
 *
 * DESCRIPTION: Initialize the membership list
 */
void MP1Node::initMemberListTable(Member *memberNode) {
	memberNode->memberList.clear();
}

/**
 * FUNCTION NAME: printAddress
 *
 * DESCRIPTION: Print the Address
 */
void MP1Node::printAddress(Address *addr)
{
    printf("%d.%d.%d.%d:%d \n",  addr->addr[0],addr->addr[1],addr->addr[2],
                                                       addr->addr[3], *(short*)&addr->addr[4]) ;    
}
