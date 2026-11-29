#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MIN_CAPACITY 1
#define MAX_CAPACITY 1000
#define INPUT_BUFFER_SIZE 1024

typedef struct QueueNode {
    int key;
    char *data;
    struct QueueNode *prev;      // towards the front (more recently used)
    struct QueueNode *next;      // towards the rear (less recently used)
    struct QueueNode *hashNext;  // next node in the same hash bucket
} QueueNode;

typedef struct {
    int capacity;
    int size;
    QueueNode *front;   // most recently used
    QueueNode *rear;    // least recently used
    QueueNode **buckets;
    int bucketCount;
} LRUCache;

/* ---------- hash map: key -> queue node ---------- */

int hashKey(const LRUCache *cache, int key)
{
    return (int)((unsigned int)key % (unsigned int)cache->bucketCount);
}

QueueNode *hashFind(const LRUCache *cache, int key)
{
    QueueNode *node = cache->buckets[hashKey(cache, key)];
    while (node != NULL && node->key != key) {
        node = node->hashNext;
    }
    return node;
}

void hashInsert(LRUCache *cache, QueueNode *node)
{
    int bucket = hashKey(cache, node->key);
    node->hashNext = cache->buckets[bucket];
    cache->buckets[bucket] = node;
}

void hashRemove(LRUCache *cache, const QueueNode *node)
{
    QueueNode **link = &cache->buckets[hashKey(cache, node->key)];
    while (*link != NULL && *link != node) {
        link = &(*link)->hashNext;
    }
    if (*link != NULL) {
        *link = node->hashNext;
    }
}

/* ---------- queue: doubly linked list, front = MRU, rear = LRU ---------- */

void queueUnlink(LRUCache *cache, QueueNode *node)
{
    if (node->prev != NULL) {
        node->prev->next = node->next;
    } else {
        cache->front = node->next;
    }

    if (node->next != NULL) {
        node->next->prev = node->prev;
    } else {
        cache->rear = node->prev;
    }

    node->prev = NULL;
    node->next = NULL;
}

void queuePushFront(LRUCache *cache, QueueNode *node)
{
    node->prev = NULL;
    node->next = cache->front;

    if (cache->front != NULL) {
        cache->front->prev = node;
    } else {
        cache->rear = node;
    }
    cache->front = node;
}

void moveToFront(LRUCache *cache, QueueNode *node)
{
    if (cache->front == node) {
        return;
    }
    queueUnlink(cache, node);
    queuePushFront(cache, node);
}

void freeQueueNode(QueueNode *node)
{
    free(node->data);
    free(node);
}

void evictLeastRecent(LRUCache *cache)
{
    QueueNode *victim = cache->rear;
    hashRemove(cache, victim);
    queueUnlink(cache, victim);
    freeQueueNode(victim);
    cache->size--;
}

char *copyString(const char *text)
{
    char *copy = malloc(strlen(text) + 1);
    if (copy != NULL) {
        strcpy(copy, text);
    }
    return copy;
}

/* ---------- cache operations ---------- */

LRUCache *createCache(int capacity)
{
    LRUCache *cache = malloc(sizeof(LRUCache));
    if (cache == NULL) {
        return NULL;
    }

    cache->capacity = capacity;
    cache->size = 0;
    cache->front = NULL;
    cache->rear = NULL;
    cache->bucketCount = capacity * 2 + 1;  // keeps chains short (load factor <= 0.5)
    cache->buckets = calloc(cache->bucketCount, sizeof(QueueNode *));
    if (cache->buckets == NULL) {
        free(cache);
        return NULL;
    }
    return cache;
}

// returns the data for `key` and marks it most recently used, or NULL if absent
const char *get(LRUCache *cache, int key)
{
    QueueNode *node = hashFind(cache, key);
    if (node == NULL) {
        return NULL;
    }

    moveToFront(cache, node);
    return node->data;
}

// returns 0 on success, -1 if memory ran out (the cache is then unchanged)
int put(LRUCache *cache, int key, const char *data)
{
    char *dataCopy = copyString(data);
    if (dataCopy == NULL) {
        return -1;
    }

    QueueNode *node = hashFind(cache, key);
    if (node != NULL) {
        free(node->data);
        node->data = dataCopy;
        moveToFront(cache, node);
        return 0;
    }

    node = malloc(sizeof(QueueNode));
    if (node == NULL) {
        free(dataCopy);
        return -1;
    }
    node->key = key;
    node->data = dataCopy;

    if (cache->size == cache->capacity) {
        evictLeastRecent(cache);
    }

    queuePushFront(cache, node);
    hashInsert(cache, node);
    cache->size++;
    return 0;
}

void freeCache(LRUCache *cache)
{
    if (cache == NULL) {
        return;
    }

    QueueNode *node = cache->front;
    while (node != NULL) {
        QueueNode *next = node->next;
        freeQueueNode(node);
        node = next;
    }
    free(cache->buckets);
    free(cache);
}

/* ---------- input handling ---------- */

void clearInputLine(void)
{
    int ch;
    while ((ch = getchar()) != '\n' && ch != EOF) {
    }
}

// reads one line without its newline; returns 1 on success, 0 if too long (discarded), -1 on EOF
int readLine(char *buffer, int size)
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

// splits off the next whitespace-separated word; returns NULL when none is left
char *nextToken(char **cursor)
{
    char *p = *cursor;
    while (isspace((unsigned char)*p)) {
        p++;
    }
    if (*p == '\0') {
        *cursor = p;
        return NULL;
    }

    char *start = p;
    while (*p != '\0' && !isspace((unsigned char)*p)) {
        p++;
    }
    if (*p != '\0') {
        *p = '\0';
        p++;
    }

    *cursor = p;
    return start;
}

int parseInt(const char *text, int *value)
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

void handleCreate(LRUCache **cache, char *args)
{
    char *sizeText = nextToken(&args);
    int capacity;

    if (sizeText == NULL || nextToken(&args) != NULL || !parseInt(sizeText, &capacity)) {
        fprintf(stderr, "Usage: createCache <size>\n");
        return;
    }
    if (capacity < MIN_CAPACITY || capacity > MAX_CAPACITY) {
        fprintf(stderr, "Capacity must be between %d and %d.\n", MIN_CAPACITY, MAX_CAPACITY);
        return;
    }
    if (*cache != NULL) {
        fprintf(stderr, "Cache already created.\n");
        return;
    }

    *cache = createCache(capacity);
    if (*cache == NULL) {
        fprintf(stderr, "Memory allocation failed.\n");
    }
}

void handlePut(LRUCache *cache, char *args)
{
    char *keyText = nextToken(&args);
    char *data = nextToken(&args);
    int key;

    if (keyText == NULL || data == NULL || nextToken(&args) != NULL || !parseInt(keyText, &key)) {
        fprintf(stderr, "Usage: put <key> <data>\n");
        return;
    }
    if (cache == NULL) {
        fprintf(stderr, "Create the cache first: createCache <size>\n");
        return;
    }
    if (put(cache, key, data) != 0) {
        fprintf(stderr, "Memory allocation failed.\n");
    }
}

void handleGet(LRUCache *cache, char *args)
{
    char *keyText = nextToken(&args);
    int key;

    if (keyText == NULL || nextToken(&args) != NULL || !parseInt(keyText, &key)) {
        fprintf(stderr, "Usage: get <key>\n");
        return;
    }
    if (cache == NULL) {
        fprintf(stderr, "Create the cache first: createCache <size>\n");
        return;
    }

    const char *data = get(cache, key);
    printf("%s\n", data != NULL ? data : "NULL");
}

int main(void)
{
    char line[INPUT_BUFFER_SIZE];
    LRUCache *cache = NULL;

    while (1) {
        int status = readLine(line, sizeof(line));
        if (status < 0) {
            break;
        }
        if (status == 0) {
            fprintf(stderr, "Input line too long.\n");
            continue;
        }

        char *cursor = line;
        char *command = nextToken(&cursor);
        if (command == NULL) {
            continue;
        }

        if (strcmp(command, "exit") == 0) {
            break;
        } else if (strcmp(command, "createCache") == 0) {
            handleCreate(&cache, cursor);
        } else if (strcmp(command, "put") == 0) {
            handlePut(cache, cursor);
        } else if (strcmp(command, "get") == 0) {
            handleGet(cache, cursor);
        } else {
            fprintf(stderr, "Unknown command '%s'. Commands: createCache, put, get, exit\n", command);
        }
    }

    freeCache(cache);
    return 0;
}
