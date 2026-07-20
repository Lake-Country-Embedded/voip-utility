/*
 * Unit tests for the thread-safe event bus.
 */

#include "unity.h"
#include "core/event_bus.h"

#include <poll.h>
#include <pthread.h>
#include <string.h>
#include <time.h>

void setUp(void) {}
void tearDown(void) {}

static vu_event_t dtmf_ev(char d)
{
    vu_event_t e;
    memset(&e, 0, sizeof(e));
    e.type = VU_EV_DTMF;
    e.call_id = 7;
    e.u.dtmf.digit = d;
    return e;
}

void test_create_destroy(void)
{
    vu_event_bus_t *b = vu_event_bus_create();
    TEST_ASSERT_NOT_NULL(b);
    TEST_ASSERT_EQUAL_UINT(0, vu_event_bus_pending(b));
    vu_event_bus_destroy(b);
}

void test_push_pop_fifo(void)
{
    vu_event_bus_t *b = vu_event_bus_create();
    vu_event_t a = dtmf_ev('1'), c = dtmf_ev('2');
    TEST_ASSERT_TRUE(vu_event_bus_push(b, &a));
    TEST_ASSERT_TRUE(vu_event_bus_push(b, &c));
    TEST_ASSERT_EQUAL_UINT(2, vu_event_bus_pending(b));

    vu_event_t out;
    TEST_ASSERT_TRUE(vu_event_bus_try_pop(b, &out));
    TEST_ASSERT_EQUAL_INT(VU_EV_DTMF, out.type);
    TEST_ASSERT_EQUAL_INT('1', out.u.dtmf.digit);   /* FIFO */
    TEST_ASSERT_TRUE(vu_event_bus_try_pop(b, &out));
    TEST_ASSERT_EQUAL_INT('2', out.u.dtmf.digit);

    TEST_ASSERT_FALSE(vu_event_bus_try_pop(b, &out));  /* empty */
    TEST_ASSERT_EQUAL_UINT(0, vu_event_bus_pending(b));
    vu_event_bus_destroy(b);
}

void test_wait_timeout(void)
{
    vu_event_bus_t *b = vu_event_bus_create();
    vu_event_t out;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    TEST_ASSERT_FALSE(vu_event_bus_wait(b, 50, &out));   /* times out */
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double ms = (t1.tv_sec - t0.tv_sec) * 1000.0 + (t1.tv_nsec - t0.tv_nsec) / 1e6;
    TEST_ASSERT_TRUE(ms >= 40.0);   /* actually waited ~50ms */
    vu_event_bus_destroy(b);
}

void test_wait_immediate(void)
{
    vu_event_bus_t *b = vu_event_bus_create();
    vu_event_t a = dtmf_ev('9');
    vu_event_bus_push(b, &a);
    vu_event_t out;
    TEST_ASSERT_TRUE(vu_event_bus_wait(b, 1000, &out));
    TEST_ASSERT_EQUAL_INT('9', out.u.dtmf.digit);
    vu_event_bus_destroy(b);
}

void test_fd_readiness(void)
{
    vu_event_bus_t *b = vu_event_bus_create();
    int fd = vu_event_bus_fd(b);
    TEST_ASSERT_TRUE(fd >= 0);

    /* Not readable while empty. */
    struct pollfd pfd = { .fd = fd, .events = POLLIN };
    TEST_ASSERT_EQUAL_INT(0, poll(&pfd, 1, 0));

    vu_event_t a = dtmf_ev('5');
    vu_event_bus_push(b, &a);
    TEST_ASSERT_EQUAL_INT(1, poll(&pfd, 1, 0));   /* readable after push */

    vu_event_t out;
    vu_event_bus_try_pop(b, &out);
    TEST_ASSERT_EQUAL_INT(0, poll(&pfd, 1, 0));   /* not readable once drained */
    vu_event_bus_destroy(b);
}

/* ---- multi-producer stress ---- */

#define PRODUCERS 4
#define PER_PRODUCER 500

static void *producer(void *arg)
{
    vu_event_bus_t *b = (vu_event_bus_t *)arg;
    for (int i = 0; i < PER_PRODUCER; i++) {
        vu_event_t e = dtmf_ev('x');
        while (!vu_event_bus_push(b, &e)) { /* retry on rare alloc failure */ }
    }
    return NULL;
}

void test_multi_producer(void)
{
    vu_event_bus_t *b = vu_event_bus_create();
    pthread_t th[PRODUCERS];
    for (int i = 0; i < PRODUCERS; i++)
        pthread_create(&th[i], NULL, producer, b);

    int received = 0;
    int expected = PRODUCERS * PER_PRODUCER;
    /* Consume concurrently with producers until we've drained them all. */
    while (received < expected) {
        vu_event_t out;
        if (vu_event_bus_wait(b, 1000, &out)) received++;
    }
    for (int i = 0; i < PRODUCERS; i++)
        pthread_join(th[i], NULL);

    TEST_ASSERT_EQUAL_INT(expected, received);
    TEST_ASSERT_EQUAL_UINT(0, vu_event_bus_pending(b));
    vu_event_bus_destroy(b);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_create_destroy);
    RUN_TEST(test_push_pop_fifo);
    RUN_TEST(test_wait_timeout);
    RUN_TEST(test_wait_immediate);
    RUN_TEST(test_fd_readiness);
    RUN_TEST(test_multi_producer);
    return UNITY_END();
}
