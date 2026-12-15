/* synteny.h - two-genome view pseudo-track. */

#ifndef SYNTENY_H
#define SYNTENY_H

#define SYNTENY_TRACK_NAME "twoGenomeView"   // "synteny" is a superTrack on hs1

struct track *syntenyTg();
/* Make the two-genome pseudo-track, or NULL if it is switched off in hg.conf. */

#endif /* SYNTENY_H */
