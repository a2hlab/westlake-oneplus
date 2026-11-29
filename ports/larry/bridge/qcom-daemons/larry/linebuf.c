/* The daemons log with printf; as init services their stdout is not a terminal, and
 * block-buffered output would arrive minutes late or never.  Make it line-buffered. */
#include <stdio.h>

__attribute__((constructor)) static void larry_line_buffered_stdout(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
}
