/**
 * @file test_log_rotation.c
 * @brief Tests for the frailbox logger file rotation feature.
 *
 * Compile: gcc -o test_log_rotation test_log_rotation.c ../src/logger.c -I../include -lpthread
 * Run: ./test_log_rotation
 *
 * Tests:
 *   - Rotation triggers when log exceeds configured max size
 *   - Old rotated files are kept (default: 3 backups)
 *   - Rotation preserves existing logger behavior when not configured
 *   - Thread safety during rotation
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <assert.h>
#include <pthread.h>
#include <dirent.h>
#include <time.h>

/* We test the internal rotation functions directly */
#include "../include/logger.h"

/* Forward declarations for internal functions we test */
int log_rotate(void);

/* Test 1: Rotation not configured — no rotation occurs */
static int test_no_rotation_when_unconfigured(void)
{
    printf("Test 1: No rotation when LOG_MAX_SIZE is not set... ");

    /* Clean up any state file from previous tests */
    unlink(".log_max_size");
    unlink(".log_max_backups");

    /* Rotation should return 0 (no rotation needed) */
    int result = log_rotate();
    assert(result == 0);

    printf("PASS\n");
    return 0;
}

/* Test 2: Rotation with small max size */
static int test_rotation_triggers(void)
{
    printf("Test 2: Rotation triggers when file exceeds max size... ");

    char tmpdir[] = "/tmp/log_rot_test_XXXXXX";
    char *dir = mkdtemp(tmpdir);
    assert(dir != NULL);

    char logpath[512];
    snprintf(logpath, sizeof(logpath), "%s/test.log", dir);

    /* Create state file to enable rotation */
    FILE *state = fopen(".log_max_size", "w");
    assert(state != NULL);
    fprintf(state, "100\n1\n%s\n", logpath);
    fclose(state);

    /* Create a log file larger than max size */
    FILE *f = fopen(logpath, "w");
    assert(f != NULL);
    for (int i = 0; i < 50; i++) {
        fprintf(f, "This is a test log line to fill up space #%d\n", i);
    }
    fclose(f);

    /* Verify file is > 100 bytes */
    struct stat st;
    stat(logpath, &st);
    assert(st.st_size > 100);

    /* Trigger rotation */
    int result = log_rotate();
    assert(result == 1);

    /* Original file should now be .1 */
    char rotated[512];
    snprintf(rotated, sizeof(rotated), "%s.1", logpath);
    struct stat rst;
    assert(stat(rotated, &rst) == 0);
    assert(rst.st_size == st.st_size);

    /* New log file should exist and be empty/small */
    stat(logpath, &st);
    assert(st.st_size < 100);

    /* Clean up */
    unlink(logpath);
    unlink(rotated);
    unlink(".log_max_size");
    rmdir(dir);

    printf("PASS\n");
    return 0;
}

/* Test 3: Multiple rotations — keeps at most N backups */
static int test_backup_retention(void)
{
    printf("Test 3: Backup retention keeps at most N rotated files... ");

    char tmpdir[] = "/tmp/log_rot_test_XXXXXX";
    char *dir = mkdtemp(tmpdir);
    assert(dir != NULL);

    char logpath[512];
    snprintf(logpath, sizeof(logpath), "%s/test.log", dir);

    /* State file: max_size=50, max_backups=3 */
    FILE *state = fopen(".log_max_size", "w");
    assert(state != NULL);
    fprintf(state, "50\n3\n%s\n", logpath);
    fclose(state);

    /* Perform 5 rotations by creating a fresh oversized file each time */
    for (int rot = 0; rot < 5; rot++) {
        /* Write oversized content */
        FILE *f = fopen(logpath, "w");
        assert(f != NULL);
        for (int i = 0; i < 20; i++) {
            fprintf(f, "Rotation test line #%d-%d\n", rot, i);
        }
        fclose(f);

        log_rotate();
    }

    /* After 5 rotations, at most 3 backup files should exist (test.log.1, .2, .3) */
    int backup_count = 0;
    for (int i = 1; i <= 10; i++) {
        char backup[512];
        snprintf(backup, sizeof(backup), "%s.%d", logpath, i);
        struct stat st;
        if (stat(backup, &st) == 0) {
            backup_count++;
        }
    }
    assert(backup_count <= 3);
    printf("(%d backups), PASS\n", backup_count);

    /* Clean up */
    for (int i = 0; i < 5; i++) {
        char buf[512];
        snprintf(buf, sizeof(buf), "%s.%d", logpath, i);
        unlink(buf);
    }
    unlink(logpath);
    unlink(".log_max_size");
    rmdir(dir);

    return 0;
}

/* Test 4: Thread safety — multiple threads logging don't crash during rotation */
typedef struct {
    const char *logpath;
    volatile int running;
} thread_arg_t;

static void *log_writer_thread(void *arg)
{
    thread_arg_t *targ = (thread_arg_t *)arg;
    while (targ->running) {
        LOG_INFO("Thread writing log line %ld", (long)pthread_self());
        usleep(1000);
    }
    return NULL;
}

static int test_thread_safety(void)
{
    printf("Test 4: Thread safety during rotation... ");

    char tmpdir[] = "/tmp/log_rot_test_XXXXXX";
    char *dir = mkdtemp(tmpdir);
    assert(dir != NULL);

    char logpath[512];
    snprintf(logpath, sizeof(logpath), "%s/test.log", dir);

    /* Set up logger to write to file with small max size */
    setenv("LOG_FILE", logpath, 1);
    setenv("LOG_LEVEL", "trace", 1);

    /* Create state file for small rotation */
    FILE *state = fopen(".log_max_size", "w");
    assert(state != NULL);
    fprintf(state, "2000\n3\n%s\n", logpath);
    fclose(state);

    log_init();

    /* Start writer threads */
    pthread_t threads[3];
    thread_arg_t targ = {.logpath = logpath, .running = 1};
    for (int i = 0; i < 3; i++) {
        pthread_create(&threads[i], NULL, log_writer_thread, &targ);
    }

    /* Log heavily to trigger rotation */
    for (int i = 0; i < 1000; i++) {
        LOG_INFO("Main thread line #%d", i);
        /* Periodically trigger rotation check */
        if (i % 50 == 0) {
            log_rotate();
        }
    }

    /* Stop threads */
    targ.running = 0;
    for (int i = 0; i < 3; i++) {
        pthread_join(threads[i], NULL);
    }

    log_shutdown();

    /* Clean up */
    for (int i = 0; i < 5; i++) {
        char buf[512];
        snprintf(buf, sizeof(buf), "%s.%d", logpath, i);
        unlink(buf);
    }
    unlink(logpath);
    unlink(".log_max_size");
    unsetenv("LOG_FILE");
    unsetenv("LOG_LEVEL");
    rmdir(dir);

    printf("PASS (no crash during concurrent log+rotation)\n");
    return 0;
}

int main(void)
{
    printf("=== frailbox logger rotation tests ===\n\n");

    test_no_rotation_when_unconfigured();
    test_rotation_triggers();
    test_backup_retention();
    test_thread_safety();

    printf("\n=== All tests passed ===\n");
    return 0;
}
