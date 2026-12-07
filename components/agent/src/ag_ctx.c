/* Context: a list of messages. Each one stores the JSON text of a content array, written out unchanged when a request is sent.
 * "Unchanged" is important: the signature of a thinking block is bound to all content before it, and it becomes invalid if a byte changes. */
#include "ag_int.h"

static void msg_free(ag_Agent *A, ag_Msg *m)
{
    A->ctx_bytes -= m->len;
    ag_realloc(A, m->json, m->cap, 0);
}

int agc_append(ag_Agent *A, char role, unsigned flags, ag_Buf *content)
{
    ag_Msg *m;
    if (content->oom || content->len < 2) {
        agb_free(content);
        return -1;
    }
    /* Two user messages in a row (the last request failed, or the user speaks right after a script result) are merged into one */
    if (A->nmsg && role == 'u' && A->msgs[A->nmsg - 1].role == 'u') {
        ag_Buf j;
        size_t add;
        m = &A->msgs[A->nmsg - 1];
        agb_init(&j, A);
        agb_put(&j, m->json, m->len - 1);           /* Remove the trailing ] */
        agb_putc(&j, ',');
        agb_put(&j, content->p + 1, content->len - 1);  /* Remove the leading [ */
        add = content->len - 1;
        agb_free(content);
        if (j.oom) {
            agb_free(&j);
            return -1;
        }
        {
            /* Take the new text first: if there is no memory for it, the stored message stays as it was */
            size_t nlen, ncap;
            char *nj = agb_detach(&j, &nlen, &ncap);
            if (!nj)
                return -1;
            ag_realloc(A, m->json, m->cap, 0);
            m->json = nj;
            m->len = nlen;
            m->cap = ncap;
        }
        m->flags |= flags;
        A->ctx_bytes += add;
        return 0;
    }
    if (A->nmsg == A->capmsg) {
        int cap = A->capmsg ? A->capmsg * 2 : 16;
        m = ag_realloc(A, A->msgs, (size_t)A->capmsg * sizeof *m, (size_t)cap * sizeof *m);
        if (!m) {
            agb_free(content);
            return -1;
        }
        A->msgs = m;
        A->capmsg = cap;
    }
    m = &A->msgs[A->nmsg];
    m->role = role;
    m->flags = flags;
    m->json = agb_detach(content, &m->len, &m->cap);
    if (!m->json)
        return -1;
    A->nmsg++;
    A->ctx_bytes += m->len;
    return 0;
}

void agc_remove_thinking(ag_Agent *A, int msg, int blk)
{
    ag_Msg *m;
    const char *end, *it, *e, *t, *te, *from, *to;
    int i = 0, count = 0;
    if (msg < 0 || msg >= A->nmsg)
        return;
    m = &A->msgs[msg];
    end = m->json + m->len;
    for (it = agj_first(m->json, end); it; it = agj_next(it, end))
        count++;
    if (count < 2)
        return;
    for (it = agj_first(m->json, end); it && i < blk; it = agj_next(it, end))
        i++;
    if (!it || agj_skip(it, end, &e) < 0 || !agj_get(it, e, "type", &t, &te) ||
        !(agj_streq(t, te, "thinking") || agj_streq(t, te, "redacted_thinking")))
        return;
    /* Remove it with one comma: after the first block, before the others. We write the text between blocks, so it has no whitespace */
    if (blk == 0) {
        from = it;
        to = e + 1;
    } else {
        from = it - 1;
        to = e;
    }
    if (*(blk == 0 ? e : it - 1) != ',')
        return;
    memmove((char *)from, to, (size_t)(end - to));
    m->len -= (size_t)(to - from);
    A->ctx_bytes -= (size_t)(to - from);
}

void agc_pop(ag_Agent *A)
{
    if (A->nmsg)
        msg_free(A, &A->msgs[--A->nmsg]);
}

void agc_clear(ag_Agent *A)
{
    int i;
    for (i = 0; i < A->nmsg; i++)
        msg_free(A, &A->msgs[i]);
    A->nmsg = 0;
}

const char *agc_drop(ag_Agent *A, int a, int b)
{
    int i, prev = -1;
    if (a < 1 || b < a || b > A->nmsg)
        return "index out of range";
    if (b == A->nmsg)
        return "the last message is the one you are answering now; it cannot be dropped";
    a--, b--;   /* Count from 0 */
    /* After deleting, the conversation must still be one the API accepts: check first, then act */
    for (i = 0; i < A->nmsg; i++) {
        ag_Msg *m = &A->msgs[i];
        if (i >= a && i <= b)
            continue;
        if (prev < 0) {
            if (m->role != 'u' || (m->flags & MSG_TOOL_RESULT))
                return "the first remaining message must be a user message that is not a script result";
        } else {
            if (A->msgs[prev].role == m->role)
                return "the remaining messages must alternate between user and assistant; drop whole user/assistant pairs";
            if ((m->flags & MSG_TOOL_RESULT) && prev != i - 1)
                return "a script result cannot stay without the assistant message that asked for it";
            if ((A->msgs[prev].flags & MSG_TOOL_USE) && prev != i - 1)
                return "an assistant message that ran a script cannot stay without its result";
        }
        prev = i;
    }
    for (i = a; i <= b; i++)
        msg_free(A, &A->msgs[i]);
    memmove(&A->msgs[a], &A->msgs[b + 1], (size_t)(A->nmsg - b - 1) * sizeof(ag_Msg));
    A->nmsg -= b - a + 1;
    return NULL;
}
