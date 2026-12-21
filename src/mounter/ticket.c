#include "ticket.h"

#include <string.h>

#define TICKET_BODY_BYTES 0x180u
#define TICKET_BODY_TITLE_KEY_OFFSET 0x40u
#define TICKET_BODY_COMMON_OFFSET 0x141u
#define TICKET_BODY_KEY_GENERATION_OFFSET 0x145u
#define TICKET_BODY_RIGHTS_ID_OFFSET 0x160u

static uint32_t readLe32(const uint8_t* at) {
    return (uint32_t)at[0] | ((uint32_t)at[1] << 8) |
           ((uint32_t)at[2] << 16) | ((uint32_t)at[3] << 24);
}

static size_t signatureSize(uint32_t type) {
    switch (type) {
    case 0x10000u:
    case 0x10003u:
        return 0x240u;
    case 0x10001u:
    case 0x10004u:
        return 0x140u;
    case 0x10002u:
    case 0x10005u:
        return 0x80u;
    default:
        return 0u;
    }
}

bool ticketParse(const uint8_t* data, size_t size, TicketInfo* out) {
    if (!data || !out || size < sizeof(uint32_t)) {
        return false;
    }
    const size_t sig_size = signatureSize(readLe32(data));
    if (sig_size == 0u || size < sig_size + TICKET_BODY_BYTES) {
        return false;
    }
    const uint8_t* body = data + sig_size;
    memcpy(out->rights_id, body + TICKET_BODY_RIGHTS_ID_OFFSET,
           TICKET_RIGHTS_ID_BYTES);
    memcpy(out->title_key, body + TICKET_BODY_TITLE_KEY_OFFSET,
           TICKET_TITLE_KEY_BYTES);
    out->common = body[TICKET_BODY_COMMON_OFFSET] == 0u;
    out->key_generation = body[TICKET_BODY_KEY_GENERATION_OFFSET];
    return true;
}

bool ticketMatchesProgram(const TicketInfo* ticket, uint64_t program_id) {
    if (!ticket) {
        return false;
    }
    uint64_t rights_title_id = 0;
    for (unsigned i = 0; i < 8u; i++) {
        rights_title_id = (rights_title_id << 8) | ticket->rights_id[i];
    }
    // Tickets in the store carry the sale rights suffix 0x800 on the title id
    // (observed: program 0x01006f8002326000 -> rights id 0x01006f8002326800).
    return rights_title_id == program_id ||
           rights_title_id == (program_id | 0x800ull);
}
