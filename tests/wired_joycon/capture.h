// a small built in logic analyser for the three rail signals
#ifndef CAPTURE_H
#define CAPTURE_H

// records gp0 (our reply), gp1 (console data) and gp2 (flow control) for about 13 ms,
// starting at the next console packet, then prints a timeline
void capture_run(void);

#endif
