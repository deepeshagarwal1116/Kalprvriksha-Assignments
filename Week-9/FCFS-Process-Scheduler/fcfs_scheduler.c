/*
 * FCFS based OS process scheduling simulator.
 *
 * Each tick sleeps TICK_SECONDS seconds (1 by default, as the spec asks for sleep(1)).
 * For quick testing, build without the delay:
 *     gcc -DTICK_SECONDS=0 fcfs_scheduler.c -o fcfs_scheduler
 */

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#ifndef TICK_SECONDS
#define TICK_SECONDS 1
#endif

#define NAME_LIMIT 50
#define HASH_BUCKETS 101
#define INPUT_BUFFER_SIZE 256
#define INITIAL_KILL_CAPACITY 4

typedef enum {
    STATE_READY,
    STATE_RUNNING,
    STATE_WAITING,
    STATE_TERMINATED
} ProcessState;

typedef enum {
    ADD_OK,
    ADD_INVALID,
    ADD_NO_MEMORY
} AddResult;

typedef struct PCB {
    int pid;
    char name[NAME_LIMIT + 1];
    int burstTime;
    int ioStartTime;     // CPU time after which the I/O starts
    int ioDuration;      // 0 means the process does no I/O
    int executedTime;
    int ioRemaining;
    int ioStarted;
    ProcessState state;
    int completionTime;
    int wasKilled;
    int inputOrder;
    struct PCB *hashNext;   // next PCB in the same hash bucket
    struct PCB *queueNext;  // next PCB in whichever queue holds this one
} PCB;

typedef struct {
    PCB *head;
    PCB *tail;
    int size;
} Queue;

typedef struct {
    int pid;
    int time;
} KillEvent;

typedef struct {
    PCB *buckets[HASH_BUCKETS];
    int processCount;
    KillEvent *kills;
    int killCount;
    int killCapacity;
    Queue ready;
    Queue waiting;
    Queue terminated;
    PCB *running;
    int clock;
} Scheduler;

/* ---------- PCB hash map (key: PID) ---------- */

static int hashPid(int pid)
{
    return (int)((unsigned int)pid % HASH_BUCKETS);
}

static PCB *hashFind(const Scheduler *scheduler, int pid)
{
    PCB *pcb = scheduler->buckets[hashPid(pid)];
    while (pcb != NULL && pcb->pid != pid) {
        pcb = pcb->hashNext;
    }
    return pcb;
}

static void hashInsert(Scheduler *scheduler, PCB *pcb)
{
    int bucket = hashPid(pcb->pid);
    pcb->hashNext = scheduler->buckets[bucket];
    scheduler->buckets[bucket] = pcb;
}

/* ---------- linked-list queues ---------- */

static void enqueue(Queue *queue, PCB *pcb)
{
    pcb->queueNext = NULL;
    if (queue->tail != NULL) {
        queue->tail->queueNext = pcb;
    } else {
        queue->head = pcb;
    }
    queue->tail = pcb;
    queue->size++;
}

static PCB *dequeue(Queue *queue)
{
    PCB *pcb = queue->head;
    if (pcb == NULL) {
        return NULL;
    }

    queue->head = pcb->queueNext;
    if (queue->head == NULL) {
        queue->tail = NULL;
    }
    pcb->queueNext = NULL;
    queue->size--;
    return pcb;
}

static void removeFromQueue(Queue *queue, PCB *target)
{
    PCB *prev = NULL;
    PCB *pcb = queue->head;
    while (pcb != NULL && pcb != target) {
        prev = pcb;
        pcb = pcb->queueNext;
    }
    if (pcb == NULL) {
        return;
    }

    if (prev != NULL) {
        prev->queueNext = pcb->queueNext;
    } else {
        queue->head = pcb->queueNext;
    }
    if (queue->tail == pcb) {
        queue->tail = prev;
    }
    pcb->queueNext = NULL;
    queue->size--;
}

/* ---------- scheduling ---------- */

static void sleepOneTick(void)
{
    if (TICK_SECONDS <= 0) {
        return;
    }
#ifdef _WIN32
    Sleep(TICK_SECONDS * 1000);
#else
    sleep(TICK_SECONDS);
#endif
}

static void terminateProcess(Scheduler *scheduler, PCB *pcb, int time, int killed)
{
    pcb->state = STATE_TERMINATED;
    pcb->completionTime = time;
    pcb->wasKilled = killed;
    enqueue(&scheduler->terminated, pcb);
}

// applied at the start of a tick: the process leaves whichever queue (or the CPU) it is in
static void applyKill(Scheduler *scheduler, int pid)
{
    PCB *pcb = hashFind(scheduler, pid);
    if (pcb == NULL || pcb->state == STATE_TERMINATED) {
        return;
    }

    if (pcb == scheduler->running) {
        scheduler->running = NULL;
    } else if (pcb->state == STATE_READY) {
        removeFromQueue(&scheduler->ready, pcb);
    } else if (pcb->state == STATE_WAITING) {
        removeFromQueue(&scheduler->waiting, pcb);
    }

    terminateProcess(scheduler, pcb, scheduler->clock, 1);
    printf("[t=%d] KILL: %s (%d) terminated\n", scheduler->clock, pcb->name, pcb->pid);
}

// I/O of every waiting process progresses in parallel; finished ones rejoin the ready queue
static void updateWaitingQueue(Scheduler *scheduler)
{
    PCB *pcb = scheduler->waiting.head;
    while (pcb != NULL) {
        PCB *next = pcb->queueNext;

        pcb->ioRemaining--;
        if (pcb->ioRemaining == 0) {
            removeFromQueue(&scheduler->waiting, pcb);
            pcb->state = STATE_READY;
            enqueue(&scheduler->ready, pcb);
            printf("[t=%d] %s (%d) finished I/O, back to ready queue\n",
                   scheduler->clock + 1, pcb->name, pcb->pid);
        }
        pcb = next;
    }
}

// after the running process uses this tick: it finishes, starts I/O, or keeps the CPU
static void updateRunningProcess(Scheduler *scheduler)
{
    PCB *pcb = scheduler->running;
    if (pcb == NULL) {
        return;
    }

    if (pcb->executedTime == pcb->burstTime) {
        scheduler->running = NULL;
        terminateProcess(scheduler, pcb, scheduler->clock + 1, 0);
        printf("[t=%d] %s (%d) completed\n", scheduler->clock + 1, pcb->name, pcb->pid);
    } else if (pcb->ioDuration > 0 && !pcb->ioStarted && pcb->executedTime == pcb->ioStartTime) {
        scheduler->running = NULL;
        pcb->state = STATE_WAITING;
        pcb->ioRemaining = pcb->ioDuration;
        pcb->ioStarted = 1;
        enqueue(&scheduler->waiting, pcb);
        printf("[t=%d] %s (%d) started I/O for %d unit(s)\n",
               scheduler->clock + 1, pcb->name, pcb->pid, pcb->ioDuration);
    }
}

static int compareKillTime(const void *a, const void *b)
{
    const KillEvent *first = a;
    const KillEvent *second = b;
    return (first->time > second->time) - (first->time < second->time);
}

static void runSimulation(Scheduler *scheduler)
{
    int nextKill = 0;
    qsort(scheduler->kills, scheduler->killCount, sizeof(KillEvent), compareKillTime);

    printf("\nExecution timeline:\n");
    while (scheduler->terminated.size < scheduler->processCount) {
        while (nextKill < scheduler->killCount && scheduler->kills[nextKill].time <= scheduler->clock) {
            applyKill(scheduler, scheduler->kills[nextKill].pid);
            nextKill++;
        }
        if (scheduler->terminated.size == scheduler->processCount) {
            break;
        }

        if (scheduler->running == NULL && scheduler->ready.size > 0) {
            scheduler->running = dequeue(&scheduler->ready);
            scheduler->running->state = STATE_RUNNING;
        }

        if (scheduler->running != NULL) {
            printf("[t=%d] CPU: %s (%d)\n", scheduler->clock, scheduler->running->name, scheduler->running->pid);
        } else {
            printf("[t=%d] CPU: idle\n", scheduler->clock);
        }

        sleepOneTick();

        if (scheduler->running != NULL) {
            scheduler->running->executedTime++;
        }
        updateWaitingQueue(scheduler);
        updateRunningProcess(scheduler);
        scheduler->clock++;
    }
}

/* ---------- report ---------- */

static int compareInputOrder(const void *a, const void *b)
{
    const PCB *first = *(const PCB *const *)a;
    const PCB *second = *(const PCB *const *)b;
    return first->inputOrder - second->inputOrder;
}

static int printReport(Scheduler *scheduler)
{
    int count = scheduler->terminated.size;
    PCB **finished = malloc(count * sizeof(PCB *));
    if (finished == NULL) {
        return -1;
    }

    int anyKilled = 0;
    for (int i = 0; i < count; i++) {
        finished[i] = dequeue(&scheduler->terminated);
        if (finished[i]->wasKilled) {
            anyKilled = 1;
        }
    }
    qsort(finished, count, sizeof(PCB *), compareInputOrder);

    printf("\n%-6s %-15s %-6s %-6s ", "PID", "Name", "CPU", "IO");
    if (anyKilled) {
        printf("%-14s ", "Status");
    }
    printf("%-11s %-8s\n", "Turnaround", "Waiting");

    for (int i = 0; i < count; i++) {
        const PCB *pcb = finished[i];
        printf("%-6d %-15s %-6d %-6d ", pcb->pid, pcb->name, pcb->burstTime, pcb->ioDuration);

        if (pcb->wasKilled) {
            char status[32];
            snprintf(status, sizeof(status), "KILLED at %d", pcb->completionTime);
            printf("%-14s %-11s %-8s\n", status, "-", "-");
            continue;
        }

        if (anyKilled) {
            printf("%-14s ", "OK");
        }
        // every process arrives at time 0, so turnaround is the completion time.
        // waiting = turnaround - CPU burst, so time spent in I/O counts as waiting;
        // this matches the spec's expected output (e.g. chrome: 18 - 10 = 8, with 3 of it in I/O).
        int turnaround = pcb->completionTime;
        printf("%-11d %-8d\n", turnaround, turnaround - pcb->burstTime);
    }

    free(finished);
    return 0;
}

/* ---------- input ---------- */

static void clearInputLine(void)
{
    int ch;
    while ((ch = getchar()) != '\n' && ch != EOF) {
    }
}

// reads one line without its newline; returns 1 on success, 0 if too long (discarded), -1 on EOF
static int readLine(char *buffer, int size)
{
    if (fgets(buffer, size, stdin) == NULL) {
        return -1;
    }

    char *newline = strchr(buffer, '\n');
    if (newline != NULL) {
        *newline = '\0';
    } else if (!feof(stdin)) {
        clearInputLine();
        return 0;
    }

    size_t length = strlen(buffer);
    if (length > 0 && buffer[length - 1] == '\r') {
        buffer[length - 1] = '\0';
    }
    return 1;
}

// splits the line into whitespace-separated words; returns how many were found
static int splitWords(char *line, char *words[], int maxWords)
{
    int count = 0;
    char *p = line;

    while (1) {
        while (isspace((unsigned char)*p)) {
            p++;
        }
        if (*p == '\0') {
            return count;
        }
        if (count == maxWords) {
            return maxWords + 1;
        }

        words[count++] = p;
        while (*p != '\0' && !isspace((unsigned char)*p)) {
            p++;
        }
        if (*p != '\0') {
            *p = '\0';
            p++;
        }
    }
}

static int parseInt(const char *text, int *value)
{
    char *end;
    errno = 0;
    long parsed = strtol(text, &end, 10);
    if (end == text || *end != '\0' || errno == ERANGE || parsed < INT_MIN || parsed > INT_MAX) {
        return 0;
    }

    *value = (int)parsed;
    return 1;
}

// I/O fields also accept "-" for "no I/O"
static int parseIoField(const char *text, int *value)
{
    if (strcmp(text, "-") == 0) {
        *value = 0;
        return 1;
    }
    return parseInt(text, value) && *value >= 0;
}

static AddResult addProcess(Scheduler *scheduler, char *words[], int lineNumber)
{
    int pid;
    int burst;
    int ioStart;
    int ioDuration;

    if (strlen(words[0]) > NAME_LIMIT) {
        printf("Line %d: name must be at most %d characters.\n", lineNumber, NAME_LIMIT);
        return ADD_INVALID;
    }
    if (!parseInt(words[1], &pid) || pid <= 0) {
        printf("Line %d: PID must be a positive number.\n", lineNumber);
        return ADD_INVALID;
    }
    if (hashFind(scheduler, pid) != NULL) {
        printf("Line %d: PID %d is already used.\n", lineNumber, pid);
        return ADD_INVALID;
    }
    if (!parseInt(words[2], &burst) || burst <= 0) {
        printf("Line %d: burst time must be a positive number.\n", lineNumber);
        return ADD_INVALID;
    }
    if (!parseIoField(words[3], &ioStart) || !parseIoField(words[4], &ioDuration)) {
        printf("Line %d: I/O start and duration must be 0 or more (or '-').\n", lineNumber);
        return ADD_INVALID;
    }
    if (ioDuration > 0 && (ioStart <= 0 || ioStart >= burst)) {
        printf("Line %d: I/O start must be between 1 and %d (burst - 1).\n", lineNumber, burst - 1);
        return ADD_INVALID;
    }

    PCB *pcb = calloc(1, sizeof(PCB));
    if (pcb == NULL) {
        return ADD_NO_MEMORY;
    }
    strcpy(pcb->name, words[0]);
    pcb->pid = pid;
    pcb->burstTime = burst;
    pcb->ioStartTime = (ioDuration > 0) ? ioStart : 0;
    pcb->ioDuration = ioDuration;
    pcb->state = STATE_READY;
    pcb->inputOrder = scheduler->processCount;

    hashInsert(scheduler, pcb);
    enqueue(&scheduler->ready, pcb);
    scheduler->processCount++;
    return ADD_OK;
}

static AddResult addKill(Scheduler *scheduler, char *words[], int lineNumber)
{
    KillEvent event;
    if (!parseInt(words[1], &event.pid) || event.pid <= 0 || !parseInt(words[2], &event.time) || event.time < 0) {
        printf("Line %d: use KILL <pid> <time> with a positive PID and a time of 0 or more.\n", lineNumber);
        return ADD_INVALID;
    }

    if (scheduler->killCount == scheduler->killCapacity) {
        int newCapacity = (scheduler->killCapacity == 0) ? INITIAL_KILL_CAPACITY : scheduler->killCapacity * 2;
        KillEvent *grown = realloc(scheduler->kills, newCapacity * sizeof(KillEvent));
        if (grown == NULL) {
            return ADD_NO_MEMORY;
        }
        scheduler->kills = grown;
        scheduler->killCapacity = newCapacity;
    }

    scheduler->kills[scheduler->killCount++] = event;
    return ADD_OK;
}

// reads process and KILL lines until an empty line or end of input; returns -1 if memory ran out
static int readInput(Scheduler *scheduler)
{
    char line[INPUT_BUFFER_SIZE];
    char *words[5];
    int lineNumber = 0;

    while (1) {
        int status = readLine(line, sizeof(line));
        if (status < 0) {
            break;
        }
        lineNumber++;
        if (status == 0) {
            printf("Line %d: line too long.\n", lineNumber);
            continue;
        }

        int count = splitWords(line, words, 5);
        if (count == 0) {
            if (scheduler->processCount > 0) {
                break;
            }
            continue;
        }

        AddResult result;
        if (strcmp(words[0], "KILL") == 0 && count == 3) {
            result = addKill(scheduler, words, lineNumber);
        } else if (count == 5) {
            result = addProcess(scheduler, words, lineNumber);
        } else {
            printf("Line %d: expected '<name> <pid> <burst> <io_start> <io_duration>' or 'KILL <pid> <time>'.\n",
                   lineNumber);
            continue;
        }
        if (result == ADD_NO_MEMORY) {
            return -1;
        }
    }

    for (int i = 0; i < scheduler->killCount; i++) {
        if (hashFind(scheduler, scheduler->kills[i].pid) == NULL) {
            printf("Ignoring KILL for unknown PID %d.\n", scheduler->kills[i].pid);
        }
    }
    return 0;
}

static void freeScheduler(Scheduler *scheduler)
{
    for (int i = 0; i < HASH_BUCKETS; i++) {
        PCB *pcb = scheduler->buckets[i];
        while (pcb != NULL) {
            PCB *next = pcb->hashNext;
            free(pcb);
            pcb = next;
        }
        scheduler->buckets[i] = NULL;
    }
    free(scheduler->kills);
    scheduler->kills = NULL;
}

int main(void)
{
    Scheduler scheduler;
    memset(&scheduler, 0, sizeof(scheduler));

    printf("Enter processes as: <name> <pid> <burst_time> <io_start_time> <io_duration>\n");
    printf("Enter kill events as: KILL <pid> <kill_time>\n");
    printf("Input ends at the first empty line after a process, so enter KILL lines before it.\n");

    if (readInput(&scheduler) != 0) {
        printf("Memory allocation failed.\n");
        freeScheduler(&scheduler);
        return 1;
    }
    if (scheduler.processCount == 0) {
        printf("No processes entered.\n");
        freeScheduler(&scheduler);
        return 0;
    }

    runSimulation(&scheduler);

    if (printReport(&scheduler) != 0) {
        printf("Memory allocation failed.\n");
        freeScheduler(&scheduler);
        return 1;
    }

    freeScheduler(&scheduler);
    return 0;
}
