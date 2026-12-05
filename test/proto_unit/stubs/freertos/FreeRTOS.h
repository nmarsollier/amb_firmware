#pragma once

/* Single-threaded host stub: critical sections are no-ops that still reference
 * their lock argument so production code compiles without unused-variable
 * warnings. */
typedef int portMUX_TYPE;

#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(mux) ((void) (mux))
#define portEXIT_CRITICAL(mux)  ((void) (mux))
