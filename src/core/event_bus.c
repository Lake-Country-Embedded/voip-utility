/*
 * voip-utility - SIP VoIP Testing Utility
 * Thread-safe event bus implementation.
 *
 * A mutex+condvar FIFO for in-process waiters, mirrored by a semaphore-mode
 * eventfd so an external epoll loop (sd_event) can poll it. The eventfd
 * counter tracks the queue length: it is incremented on push and decremented
 * on every successful dequeue, regardless of which pop path was used.
 */

#include "core/event_bus.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

typedef struct ev_node {
    vu_event_t ev;
    struct ev_node *next;
} ev_node_t;

struct vu_event_bus {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    ev_node_t *head;
    ev_node_t *tail;
    size_t pending;
    int efd;   /* semaphore-mode eventfd, or -1 */
};

vu_event_bus_t *vu_event_bus_create(void)
{
    vu_event_bus_t *bus = calloc(1, sizeof(*bus));
    if (!bus) return NULL;

    if (pthread_mutex_init(&bus->lock, NULL) != 0) {
        free(bus);
        return NULL;
    }
    if (pthread_cond_init(&bus->cond, NULL) != 0) {
        pthread_mutex_destroy(&bus->lock);
        free(bus);
        return NULL;
    }
    /* A missing eventfd is tolerated: in-process waiting still works. */
    bus->efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC | EFD_SEMAPHORE);
    return bus;
}

void vu_event_bus_destroy(vu_event_bus_t *bus)
{
    if (!bus) return;
    ev_node_t *n = bus->head;
    while (n) {
        ev_node_t *next = n->next;
        free(n);
        n = next;
    }
    if (bus->efd >= 0) close(bus->efd);
    pthread_cond_destroy(&bus->cond);
    pthread_mutex_destroy(&bus->lock);
    free(bus);
}

bool vu_event_bus_push(vu_event_bus_t *bus, const vu_event_t *ev)
{
    if (!bus || !ev) return false;

    ev_node_t *node = malloc(sizeof(*node));
    if (!node) return false;
    node->ev = *ev;
    node->next = NULL;

    pthread_mutex_lock(&bus->lock);
    if (bus->tail) bus->tail->next = node;
    else bus->head = node;
    bus->tail = node;
    bus->pending++;
    pthread_cond_signal(&bus->cond);
    pthread_mutex_unlock(&bus->lock);

    if (bus->efd >= 0) {
        uint64_t one = 1;
        ssize_t w = write(bus->efd, &one, sizeof(one));
        (void)w;   /* best-effort; the condvar is the in-process source of truth */
    }
    return true;
}

/* Dequeue one node into *out. Caller must hold bus->lock. */
static bool pop_locked(vu_event_bus_t *bus, vu_event_t *out)
{
    ev_node_t *node = bus->head;
    if (!node) return false;

    bus->head = node->next;
    if (!bus->head) bus->tail = NULL;
    bus->pending--;
    if (out) *out = node->ev;
    free(node);
    return true;
}

/* Consume one eventfd token so the fd's readiness tracks the queue length. */
static void drain_efd_one(vu_event_bus_t *bus)
{
    if (bus->efd < 0) return;
    uint64_t v;
    ssize_t r = read(bus->efd, &v, sizeof(v));
    (void)r;
}

bool vu_event_bus_try_pop(vu_event_bus_t *bus, vu_event_t *out)
{
    if (!bus) return false;
    pthread_mutex_lock(&bus->lock);
    bool got = pop_locked(bus, out);
    pthread_mutex_unlock(&bus->lock);
    if (got) drain_efd_one(bus);
    return got;
}

bool vu_event_bus_wait(vu_event_bus_t *bus, int timeout_ms, vu_event_t *out)
{
    if (!bus) return false;

    pthread_mutex_lock(&bus->lock);
    bool got = false;

    if (bus->head) {
        got = pop_locked(bus, out);
    } else if (timeout_ms == 0) {
        got = false;
    } else if (timeout_ms < 0) {
        while (!bus->head) pthread_cond_wait(&bus->cond, &bus->lock);
        got = pop_locked(bus, out);
    } else {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += timeout_ms / 1000;
        ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000L;
        }
        int rc = 0;
        while (!bus->head && rc == 0) {
            rc = pthread_cond_timedwait(&bus->cond, &bus->lock, &ts);
        }
        got = pop_locked(bus, out);
    }

    pthread_mutex_unlock(&bus->lock);
    if (got) drain_efd_one(bus);
    return got;
}

int vu_event_bus_fd(const vu_event_bus_t *bus)
{
    return bus ? bus->efd : -1;
}

size_t vu_event_bus_pending(vu_event_bus_t *bus)
{
    if (!bus) return 0;
    pthread_mutex_lock(&bus->lock);
    size_t p = bus->pending;
    pthread_mutex_unlock(&bus->lock);
    return p;
}
