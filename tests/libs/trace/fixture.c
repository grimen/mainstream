/* SPDX-License-Identifier: Apache-2.0 */
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/time.h>
#include <time.h>
/* Each delivery can add one span. Stop the timer after a fixed number of them so the span count
 * does not grow with the wall time this process happens to take. */
#define ALARM_LIMIT 32
static atomic_int alarms;
static void on_alarm(int n)
{
    (void)n;
    if (atomic_fetch_add(&alarms, 1) + 1 >= ALARM_LIMIT) {
        struct itimerval off = {{0, 0}, {0, 0}};
        setitimer(ITIMER_REAL, &off, 0);
    }
}
/* Sleeps at least one millisecond in total, also when the alarm interrupts it. */
static void leaf(void)
{
    struct timespec t = {0, 1000000};
    while (nanosleep(&t, &t))
        ;
}
static void middle(void)
{
    leaf();
    leaf();
}
static void *worker(void *p)
{
    (void)p;
    middle();
    return 0;
}
extern void traced_component(void);
int main(void)
{
    pthread_t t;
    signal(SIGALRM, on_alarm);
    struct itimerval timer = {{0, 100}, {0, 100}};
    setitimer(ITIMER_REAL, &timer, 0);
    traced_component();
    middle();
    pthread_create(&t, 0, worker, 0);
    pthread_join(t, 0);
    timer.it_value.tv_usec = timer.it_interval.tv_usec = 0;
    setitimer(ITIMER_REAL, &timer, 0);
    return 0;
}
