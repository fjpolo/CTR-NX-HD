#include <macros.h>

// NOTE(aalhendi): Retail libetc dispatches callback registration through this
// resident table at 0x8008c020; this declaration names existing storage only.
struct PsxCallbackDispatch
{
	CTR_P32(void *) unused0;
	CTR_P32_FN(void *, dmaCallback, s32, void *);
	CTR_P32_FN(void *, intrCallback, s32, void *);
	CTR_P32_FN(s32, resetCallback, void);
	CTR_P32(void *) unused4;
	CTR_P32_FN(void *, vsyncCallback, s32, void *);
};

extern struct PsxCallbackDispatch *psxCallbackDispatch;

s32 ResetCallback(void)
{
	return psxCallbackDispatch->resetCallback();
}

void *InterruptCallback(s32 irq, void *func)
{
	return psxCallbackDispatch->intrCallback(irq, func);
}

void *DMACallback(s32 dma, void *func)
{
	return psxCallbackDispatch->dmaCallback(dma, func);
}

void *VSyncCallback(void (*func)(void))
{
	return psxCallbackDispatch->vsyncCallback(4, (void *)func);
}
