/*
 * pan_writer_probe.c: "has this context an unsubmitted GPU write to the memory behind `res`?" for the panel twins of libsweetgl
 * (eagl_mesa.c pt_refresh, cheetah stage e4h, 2026-11-27). Panfrost keeps, per context, the batch that writes each resource until the batch
 * is submitted (ctx->writers, pan_job.c:282 insert / :131 remove at submit). At CA's glFlush the display surface CA drew this frame is still
 * in that table; the other one is not. The comparison is by BO, not by resource: eagl's import cache may have re-imported the surface as a new
 * resource, and both resources then share one panfrost BO (one GEM handle per surface, sweet_drm_csf.c drmPrimeFDToHandle).
 * Compiled only into the CSF build (build-dylib.sh); eagl_mesa.c references it weakly.
 */
#include "pan_context.h"
#include "pan_resource.h"

int sweet_pan_bo_written(struct pipe_context *pipe, struct pipe_resource *res);

int sweet_pan_bo_written(struct pipe_context *pipe, struct pipe_resource *res)
{
	struct panfrost_context *ctx = pan_context(pipe);
	struct panfrost_bo *bo;

	if (!ctx || !res || !ctx->writers)
		return -1;
	bo = pan_resource(res)->bo;
	hash_table_foreach(ctx->writers, ent) {
		const struct panfrost_resource *w = ent->key;

		if (w && w->bo == bo)
			return 1;
	}
	return 0;
}
