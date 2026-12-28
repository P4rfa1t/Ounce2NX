#pragma once

/*
 * Which of a game's logs stay when the next start opens a new last.log.
 *
 * A run that stops by itself writes its summary into its log too, in a line
 * of its own near the end (O2N_LOG_RUN_END). The next start reads it there:
 * the log of a run that failed becomes crash.log and stays until another run
 * fails, any other log becomes prev.log for one start.
 */

#include <stdbool.h>

/* What the line has after its level letter; the summary follows. */
#define O2N_LOG_RUN_END "run ended: "

/* The log at path ends with the line of a run that failed (o2n_run_failed).
   False for a log without the line: the game was closed, or it hung. */
bool o2n_log_run_failed(const char *path);

/* Moves dir's last.log out of the way: to crash.log when its run failed,
   else to prev.log. The prev.log there goes in both cases, so it is never an
   older start than the one before. */
void o2n_log_rotate(const char *dir);
