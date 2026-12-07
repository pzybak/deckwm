/* Intrusive doubly linked list. */
#ifndef DECKWM_LIST_H
#define DECKWM_LIST_H

#include <stdbool.h>
#include <stddef.h>

struct list {
    struct list *prev, *next;
};

#define container_of(ptr, type, member) \
    ((type *)(void *)((char *)(ptr) - offsetof(type, member)))

static inline void list_init(struct list *l)
{
    l->prev = l->next = l;
}

/* Insert elm right after pos. list_insert(head, x) prepends,
 * list_insert(head->prev, x) appends. */
static inline void list_insert(struct list *pos, struct list *elm)
{
    elm->prev = pos;
    elm->next = pos->next;
    pos->next->prev = elm;
    pos->next = elm;
}

static inline void list_append(struct list *head, struct list *elm)
{
    list_insert(head->prev, elm);
}

static inline void list_remove(struct list *elm)
{
    elm->prev->next = elm->next;
    elm->next->prev = elm->prev;
    elm->prev = elm->next = elm;
}

static inline bool list_empty(const struct list *l)
{
    return l->next == l;
}

static inline size_t list_length(const struct list *l)
{
    size_t n = 0;
    for (const struct list *e = l->next; e != l; e = e->next)
        n++;
    return n;
}

#define list_for_each(pos, head, member)                                   \
    for (pos = container_of((head)->next, __typeof__(*pos), member);       \
         &pos->member != (head);                                           \
         pos = container_of(pos->member.next, __typeof__(*pos), member))

#define list_for_each_reverse(pos, head, member)                           \
    for (pos = container_of((head)->prev, __typeof__(*pos), member);       \
         &pos->member != (head);                                           \
         pos = container_of(pos->member.prev, __typeof__(*pos), member))

#define list_for_each_safe(pos, tmp, head, member)                         \
    for (pos = container_of((head)->next, __typeof__(*pos), member),       \
         tmp = container_of(pos->member.next, __typeof__(*pos), member);   \
         &pos->member != (head);                                           \
         pos = tmp,                                                        \
         tmp = container_of(pos->member.next, __typeof__(*pos), member))

#endif
