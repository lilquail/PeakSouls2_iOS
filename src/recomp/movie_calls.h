// Force-include only for the New Game controller, after scholar_symbols.h.
// All original player functions remain available to unrelated guest code.
#undef F_14003e610
#undef F_14003e5d0
#undef F_14003e690
#undef F_14003e6d0
#undef F_14003e3d0
#define F_14003e610 movie_start
#define F_14003e5d0 movie_finished
#define F_14003e690 movie_release
#define F_14003e6d0 movie_skip
#define F_14003e3d0 movie_abort
