/*
 * The Vulkan backend (vk.h): creation, the backend operations, and the
 * queue policy's events (src/raster/policy.h) carried out on the device.
 *
 * Memory
 * ------
 * Four buffers of the backend's own, a fifth above 1x, one or two more
 * once a checkpoint begins, one per batch, and one for each frame in
 * flight once one is taken, plus an optional synchronous display buffer:
 *   - VRAM, the 1x plane: 1024 x 512 pixels as 512 x 512 32-bit words, two
 *     pixels a word (src/vk/shaders/vram.glsl). Every shader
 *     gives each word one owner invocation, which reads, changes and writes
 *     it, so transfers at odd x or of odd widths keep the other half.
 *   - above 1x, the scaled plane, 1024N x 512N pixels in the same layout,
 *     as described in "The scaled plane". Both planes prefer device-local
 *     memory. At 1x and 2x on an integrated GPU, a cacheable mapping
 *     takes priority so the host can read small display areas and 1x
 *     VRAM directly after waiting (transfer.c, finish_mapped).
 *   - the palette pool: the queue policy's slots (JBI_VK_POOL 16-bit
 *     entries) and two areas of 256 entries beyond them, device-local.
 *     SNAPSHOT copies a CLUT out of VRAM into its slot (snapshot.comp,
 *     consecutive ones in one dispatch: "Palettes"), PALETTE_MOVE goes
 *     through the first area (a copy may not overlap itself), and
 *     PALETTE_SAVE and PALETTE_RESTORE use the second. Only those write
 *     it; draw.comp reads a 4- or 8-bit primitive's palette from the slot
 *     its record names (texture.glsl).
 *   - the marks, host-visible: a word (transfer.c, "the mark": a readback
 *     that did not run is a lost device), a word a batch (batch.c,
 *     "Marks": a submission that did not run is one too) and a word a
 *     frame in flight (transfer.c, "Frames in flight"), each in a slot
 *     of 256 bytes, whole atoms of its own (vk_state.h), zeroed by the
 *     host at creation (marks_zero).
 *   - the readback buffer, all of VRAM at first, host-visible (cached
 *     where there is such memory): an unmapped store copies its rows into
 *     it and waits, in bands of rows where a scaled plane's are more than
 *     it holds (transfer.c, read_rows); a scanout's dispatch packs the
 *     pixels it shows into it, in the frame's layout, and it grows to
 *     hold a whole frame where memory allows (transfer.c, "Scanout").
 *   - scratch, 1 MiB after the pool's entries in its buffer: the serial
 *     copy's row, a scaled store's averaged pixels (scratch.glsl). In the
 *     pool's buffer so that the backend binds four storage buffers, the
 *     most every device has for a stage.
 *   - with depth export on, its plane, after scratch in the pool's
 *     buffer for the same reason ("Depth").
 *   - a readback buffer for each frame in flight, host-visible (cached
 *     where there is such memory), made when a frame is first taken so,
 *     grown to hold its rows and depths (transfer.c, "Frames in flight").
 *   - an independent cached mapping on integrated devices for large
 *     synchronous RGBA images (transfer.c, jbi_vk_frame_view). It stays
 *     valid across all other reads, frame submissions and scale changes.
 *   - the saved planes, device-local, made by the first checkpoint_begin
 *     (the scaled one by the first at that scale) and kept until the
 *     backend goes (the scaled one until the scale changes): what a
 *     rollback puts back ("Checkpoints").
 *   - each batch's staging (below), host-visible (coherent where there is
 *     such memory): what the CPU hands the device, loads' pixels and the
 *     drawing dispatches' records and bin lists ("Drawing").
 * Memory that is not host-coherent is flushed after the CPU writes staging
 * (when its batch is submitted) and invalidated before the CPU reads the
 * readback buffer, from nonCoherentAtomSize-aligned offsets (loader.c).
 * The driver's own host allocations use its allocator, not the
 * configuration's (as thread stacks do in the software backend); every
 * allocation of the backend itself goes through the configuration's.
 *
 * Batches
 * -------
 * Commands are recorded into the open batch, one of JBI_VK_BATCHES, each
 * with a command buffer, a descriptor set and JBI_VK_STAGING bytes of
 * staging. A batch is submitted when something needs its results (store,
 * scanout, destroy), on flush (so that queued work starts), or when its
 * staging, command or drawing budget is used up (the last so that no
 * submission runs long enough for a driver to stop it: vk_state.h,
 * JBI_VK_BATCH_WORK, and draw.c, "Work"); then the next batch opens, after
 * waiting for the device to finish that batch's previous submission. So
 * staging lives exactly as long as the batch that reads it, the CPU runs
 * at most JBI_VK_BATCHES batches ahead of the device, and a load returns
 * without waiting for the device: its pixels are copied into staging
 * before it returns.
 *
 * Loads. GP0 hands a load to the backend a row at a time from a buffer on
 * its stack (src/core/gp0.c, load_words). Each row goes to staging at
 * once, and a load is kept pending, not recorded, until another command
 * comes: a row that continues the pending load (the next VRAM row of the
 * same x, width and mask, with its pixels right after the pending ones in
 * the same staging) extends it. A 512-row upload becomes one dispatch a
 * plane.
 *
 * Palettes. A SNAPSHOT is held too, its CLUT's place, its slot and its
 * entries in four words of staging, not recorded, and the next SNAPSHOT
 * joins it (snapshot, below), so that a run of them is one dispatch of
 * snapshot.comp, a workgroup each, with one barrier before it, where each
 * would have been a copy behind a barrier of its own (a frame of the
 * benchmark's heavy workload has about a thousand). One joins the run
 * only where its pool words miss every word the run's snapshots span
 * (their order within a dispatch is free, so none may write what another
 * does: one that would goes after them, as do all at JBI_VK_SNAPS_MAX)
 * and its entries follow theirs in the same staging. The run is recorded
 * before any other command (jbi_vk_cmd, and the submission that ends its
 * batch), so the snapshots run after everything recorded before the first
 * of them and before everything after the last, exactly where each would
 * have been recorded alone: they read only VRAM and write only the pool,
 * so nothing among them sees another. A pending load is recorded before a
 * SNAPSHOT is held (it came first, and may write the CLUT), so a load
 * pending with a run came after it, and the run is recorded first. A
 * rollback drops a held run as it drops the pending load (Checkpoints).
 *
 * Synchronisation
 * ---------------
 *   - Completion: one timeline semaphore per backend. Every submission
 *     signals the next value; a batch remembers its value, and waiting for
 *     it (vkWaitSemaphores) is how the CPU knows the device is done with
 *     the batch's command buffer, staging and descriptor set, and with the
 *     readback buffer's contents. No fences. A dropped submission reaches its
 *     value too, so each batch's last command writes its value to its
 *     mark, which is read after the wait, before the batch is used again
 *     and before anything is read back (batch.c, "Marks").
 *   - Between commands: every command reads or writes VRAM or the pool,
 *     in the order the backend's operations and the policy's events came.
 *     Before each command but the first a batch records, a global memory
 *     barrier makes every compute-shader and transfer write available and
 *     visible to the next command's compute-shader and transfer reads and
 *     writes (which also orders writes after earlier reads). The first
 *     command of a batch gets the same barrier when anything was submitted
 *     before: a barrier's first scope reaches every command submitted
 *     earlier on the queue, so it orders batches too. Dispatches within a
 *     command never conflict, because each word has one owner. The coarse
 *     barrier is right for transfers, which mostly run alone, and orders
 *     drawing dispatches ("Drawing") among themselves and with everything
 *     around them the same way.
 *   - Host access: the CPU's writes to staging reach the device through
 *     the queue submission (which makes earlier host writes available and
 *     visible to it); a readback's copy (or a scanout's dispatches) is
 *     followed by a barrier to the host, and the CPU reads after waiting
 *     for the batch's value.
 *   - Within the serial copy (copy_rows.comp), one workgroup orders its
 *     rows with memoryBarrierBuffer and barrier on coherent VRAM.
 *   - The policy's palette-slot lifetime rule (policy.h, "The sink"): a
 *     slot is written (SNAPSHOT, PALETTE_MOVE, PALETTE_RESTORE) by a
 *     command recorded in event order (a SNAPSHOT's with the run it is
 *     held in, before any later command: "Palettes"), so after every
 *     dispatch recorded earlier that reads it, with the barrier between
 *     them ordering the write after those reads; a PALETTE_SAVE reads its
 *     slots before anything later writes them for the same reason. A
 *     primitive's record names its palette slot (jbi_rec_draw.clut).
 *     Its dispatch or a copy for its deferred 1x pass is recorded before any
 *     event that may write that slot again: a queued one's at
 *     the FLUSH that ends its queue, before the PALETTE_MOVE or SNAPSHOT
 *     after it; a released one (DRAW, whose palettes take slots in turn
 *     through the whole pool, policy.h, "The pool") before anything else
 *     is recorded, but for a SNAPSHOT into slots no released record reads
 *     ("Palettes ahead", under Drawing), which therefore writes none that
 *     an unrecorded dispatch needs. So pool entries stay valid until their
 *     readers finish without the CPU keeping or waiting for anything,
 *     across the batches in flight too: one buffer, written only by
 *     commands on one queue, each after the barrier.
 *
 * Teardown. Destroying a buffer, its memory, a command pool, a descriptor
 * pool or a pipeline is valid only once the device has finished every
 * submission that uses it, and destroying the device only once all of its
 * objects are gone. Teardown (destroy, and a creation that fails after
 * submitting its first work) establishes that with vkDeviceWaitIdle,
 * tried three times. If that never succeeds (a lost or broken device, or
 * a failed timeline wait followed by a failed idle wait), nothing the
 * device may still use is destroyed: the device's objects, the device and
 * the instance are left, leaked, with a message, the debug messenger is
 * destroyed (always valid) so that no callback reaches freed memory, and
 * only the backend's own host memory is freed. A leak is the one outcome
 * the specification allows there; the process can still exit.
 *
 * Drawing
 * -------
 * This version draws every primitive at 1x: fills, triangles (untextured
 * and textured, perspective-correct ones too), lines and rectangles
 * (untextured and textured), and checkpoints ("Checkpoints" below), and
 * above 1x every primitive in the passes the software backend draws it
 * in: fills in both planes, triangles, lines and rectangles in the 1x
 * pass (where the 1x plane has one: "The scaled plane") and the scaled
 * pass ("The scaled pass"). vk_submit still counts a primitive it would
 * not draw (jbi_vk_unsupported_draws, jbi_vk_draws), which no primitive
 * is at any scale, so that a comparison fails rather than agrees by luck
 * should one ever be; the policy sees every one.
 *
 * The queue policy runs in the software backend's mode for the same
 * configuration (set_mode): with one thread at 1x no queue, each
 * primitive a DRAW, otherwise a queue of JBI_VK_QUEUE_MAX, split between
 * threads with more than one (self-sampling primitives ALONE), with the
 * scaled plane above 1x. Soft's mode, not a GPU's own, because the two must release the
 * same work at the same moments for their raw planes to agree
 * (src/core/backend.h, "Released work"), which the parity runner and the
 * seed traces compare. Untextured primitives, lines among them, read
 * nothing but the pixels they write, never self-sample and are never
 * ALONE; textured triangles and rectangles are below ("Textures").
 *
 * At scales above 1x with exact_1x and no checkpoint, QUEUE holds
 * primitives in the raw ring in draw.c until FLUSH. The displayed
 * pass draws there, except that a lone clear can wait over unrelated
 * loads to initialise the next pass. The 1x pass can stay in the ring
 * with its own copy of the used pool slots until an access needs it
 * or a clear replaces it (raster/defer.h). ALONE and self-sampling
 * keep the order of both passes. The records below are built when
 * drawn in this mode, always before a change in configuration.
 *
 * The ordinary queue (draw.c). Each primitive drawn becomes its record
 * (src/raster/setup.h: jbi_fill_rec, jbi_tri_rec, jbi_line_rec,
 * jbi_rect_rec, with the software backend's 1x pass options) when its
 * event comes, so that a later configuration (dithering) cannot change it,
 * and is kept on the CPU in event order with the 32x32-pixel tiles it may
 * write, which the hazards count (draw.c, rec_blocks): a fill's
 * rectangle, wrapping; for a triangle, the reach of its spans on each
 * tile row within its bounds, outside which it covers no pixel; for a
 * line, exactly the tiles holding a pixel it draws (per tile column or
 * row along its major axis, the minor coordinates between those at its
 * ends there); for a rectangle, its bounds. When it is drawn it is
 * binned the same way into the finer bins of its plane that draw.comp
 * draws (draw.c, "Bins"). A primitive whose record draws nothing
 * (setup.h) is not kept.
 * QUEUE adds a record and FLUSH draws them all. DRAW adds one and releases it: released
 * records are drawn before any dependent command (jbi_vk_reserve and
 * jbi_vk_submit draw them first, and so does a QUEUE after a change of
 * mode), so consecutive DRAWs share dispatches while every later command,
 * a raw read included, still finds them drawn, as the software backend's
 * drawing at once leaves them; a POKE (write_raw) lands after them, as it
 * must. At most JBI_VK_QUEUE_MAX records wait: the policy's queue flushes
 * there, and released ones are drawn at that count.
 *
 * Independent uploads. A load that touches none of the released run's
 * texture or destination tiles can be staged ahead of it, including
 * across a submission. Older snapshots still run before the load.
 * A raw write always draws the run first.
 *
 * Palettes ahead. A SNAPSHOT can also precede released records (held,
 * with the run it joins: "Palettes"; snapshot,
 * queue_meets_snapshot), as its run is recorded before any other
 * command, the released draws' included: no released record may write a
 * tile of its CLUT (by the records' tiles), so the copy reads the CLUT as
 * the released draws leave it, and none reads a pool entry it writes (the
 * records' palettes span pool_lo..pool_hi - 1), so none sees its palette
 * replaced. Otherwise the run is drawn first, as for any command. A
 * SNAPSHOT writes only the pool, which no raw read or comparison sees, so
 * the released work is still all drawn before anything that can observe
 * it. The policy hands a DRAW's palette slots of their own until its pool
 * fills (policy.h, "The pool"), so a frame's run of released draws, which
 * at 1x on one thread loads a palette every few primitives, is no longer
 * cut at each load, only at a SNAPSHOT that meets it: one whose slots
 * overlap pool_lo..pool_hi - 1, which spans every entry from the lowest
 * slot a held record reads to the end of the highest (so once the pool
 * has started again at slot 0 under a held record of slot 256, say, a
 * snapshot into 0 still passes, and the next one into 256 draws the run
 * first), or one whose CLUT, wrapping at x = 1024, lies in a tile a held
 * record may write. A pending load is recorded before the copy
 * (snapshot), as it came before it.
 *
 * Dispatches (jbi_vk_draw_queue). The records, in order, a pass at a
 * time (the 1x pass, then above 1x the scaled pass: each record says
 * which it is drawn in, draw.c), in dispatches of draw.comp, each with
 * one of its four pipelines (its pass's, with the perspective-correct
 * code where a record given it is a perspective-correct triangle, and
 * without it, a fifth of the size or less and four to six times the
 * waves at once, where none is: draw.c, "Pipelines"; shaders.c makes
 * those of a scale before anything draws at it), each taking as many
 * records as fit JBI_VK_CHUNK bytes of staging with their bins' headers
 * and entries: at least one (any one primitive does, covering every bin
 * of both planes), so neither a long queue, nor a bin listing thousands
 * of records, nor a triangle over all of an 8x plane is ever too large,
 * and nothing is dropped. The records are binned (draw.c, "Bins") into
 * the squares of 32 x 32 pixels of their plane they may write, the 1x
 * tiles at 1x and 32 x 32 scaled pixels in the scaled pass, by the same
 * reasoning as their tiles. A dispatch's staging holds the records as
 * built, a header per bin with records (the bin, row << 8 | column, and
 * its entries' first and count) and the entries, each a record's word
 * offset, bin by bin in queue order. Each workgroup has 32 invocations,
 * eight pixels each (four groups per bin), or sixteen in the scaled
 * perspective pipeline with shared rows and no depth export (two groups).
 * They load the colours once or initialise them from a covering fill.
 * The invocations can share rows differently for each record, ordering
 * access to shared colours and any exported depths with a barrier. Each
 * pixel has one owner per record and each word one writer at the end.
 * No atomics or interlock are needed. No record reaches a pixel
 * outside its bins, so bins are independent. A barrier comes before
 * every command (Synchronisation), so successive dispatches, and the
 * transfers and snapshots at which the policy ends a queue (its hazards),
 * are ordered with the drawing. A dispatch's staging is reserved in the
 * batch it is recorded in (jbi_vk_reserve submits the open batch first
 * when it has no room), flushed with the batch where memory is not
 * coherent, and reused only after the wait for that batch's timeline
 * value (Batches).
 *
 * Textures (draw.comp, texture.glsl). A textured record's invocations
 * read texels and, with the cache off, CLUT entries from VRAM words other
 * workgroups of the dispatch own, and palettes from the pool. That is
 * right only if no record of the dispatch writes what another reads: the
 * policy's hazards see to it within its queue (a primitive that reads
 * what a queued one writes, or writes what one reads, flushes it first),
 * and draw.c applies the same rule to a run of released DRAWs, which the
 * software backend draws one at a time and this one together: a record
 * that would meet the run's tiles so has the run drawn first, by the
 * policy's own read tiles (jbi_policy_read_tiles) and the 1x tiles the
 * record may write (its bins only split the dispatch, draw.c).
 * A primitive that reads tiles it writes itself must be drawn as one
 * thread draws it, so the policy's ALONE, and a released DRAW that does,
 * are drawn by one invocation, serially (draw.comp, pc.serial): rows top
 * to bottom, pixels left to right, each written to VRAM before the next
 * is drawn, on any number of threads, after everything recorded before.
 * Perspective-correct triangles (JBI_RM_PERSP) are evaluated from their
 * expanded planes at each segment's ends, as soft's persp_span does
 * at 1x with the configuration's persp_span_1x. Within a part of a
 * row, a segment's end is reused as the next one's start
 * (draw.comp, persp_segment). That code is most of draw.comp, so it is
 * only in the pipelines of dispatches that hold such a triangle (draw.c,
 * "Pipelines"). Textured rectangles (rect_line.glsl) step their texels
 * from the top-left corner, by -1 where flipped, as soft's draw_rect
 * does; their tiles are their bounds.
 *
 * The scaled plane
 * ----------------
 * Above 1x the software backend keeps a second VRAM, 1024N x 512N pixels,
 * each 1x pixel an N x N block of it (src/soft/soft.c), which this backend
 * keeps on the device as the scaled plane (scaled.c, vram.glsl): 512N x
 * 512N words, two pixels a word, row Y's words from Y * 512N, so 4 MiB at
 * 2x, 9 MiB at 3x and 64 MiB at 8x, half of the 128 MiB a storage buffer
 * is sure to reach (maxStorageBufferRange, checked: a scale beyond the
 * device's is refused at creation, JBI_VK_UNSUPPORTED, and configure keeps
 * the old one). At an odd N a 1x pixel's block starts at an odd column
 * every other pixel, so a word can hold two blocks' pixels; every shader
 * that writes it owns whole scaled words and works out each half's 1x
 * pixel by itself, as at 1x.
 *
 * Shaders reach it through binding 3 (bindings.glsl: hvram[], plane_get
 * and plane_set with plane 1; at 1x VRAM is bound there and never reached
 * through it), with the scale N in their push constants: draw.comp's
 * pc.n (1 the 1x pass, N the scaled pass: "The scaled pass" below),
 * load.comp's and copy.comp's plane and plane size, replicate.comp's and
 * average.comp's n.
 *
 * Configure at any scale (also the same one) is the software backend's:
 * the policy's configure draws the queue and fills in every stale tile
 * from the old plane, then the new plane is made from the 1x one
 * (replicate.comp). A new scale waits for the device to finish (the old
 * plane, the checkpoint's copy of it and the descriptor sets that name the
 * plane may be in use until then), lets the checkpoint's copy go, makes
 * the new plane before the old goes (without memory for it the old scale
 * and picture stay, logged, as in soft; at creation jb_create then reports
 * no memory), and points every batch's descriptor set at it.
 *
 * Transfers write both planes as soft's do (src/soft/transfer.c): a load
 * puts each pixel into its 1x pixel and into the N x N block (load.comp
 * with b = N), the mask checked by each plane pixel's own bit; a copy in
 * the scaled plane is the 1x copy with every coordinate and size times N,
 * the mask per scaled pixel; a fill is drawn in both passes, a record
 * each (draw.comp, scaled.glsl's apply_hfill); a raw write (POKE)
 * reaches one plane only, in its own pixels. A store above 1x averages
 * each 1x pixel's block on the device (average.comp into scratch, then
 * read back), as jbi_soft_hires_average: each component (sum + N^2 / 2)
 * / N^2, the mask bit of the block's top-left pixel. store_1x reads the
 * 1x plane. A 15-bit scanout above 1x packs the scaled pixels it shows
 * on the device and reads them back at once; a 24-bit one packs the 1x
 * rows' bytes it shows, and the CPU repeats each byte triple N times,
 * each row N times (transfer.c, "Scanout").
 *
 * Stale tiles (exact_1x off above 1x) are the policy's: it marks the 1x
 * tiles of primitives drawn into the scaled plane only (fills are drawn
 * into both), carries marks with copies, and before anything reads them
 * at 1x (a 4- or 8-bit primitive's texels and CLUT, store_1x, a 24-bit
 * scanout, set_exact_1x, configure, the test-only resolves) emits RESOLVE,
 * after drawing the queue; its checkpoint keeps and puts back the marks.
 * RESOLVE is one dispatch of average.comp over the listed tiles, a
 * workgroup a tile, each 1x pixel its block's average: on the device, in
 * command order like everything else, so nothing waits and no plane goes
 * through the CPU. FLUSH's fills_only_1x is the same skip as the policy's
 * (jbi_policy_skips_1x), which draw.c reads when it queues a record.
 *
 * The scaled pass
 * ---------------
 * (draw.c, draw.comp, scaled.glsl.) Above 1x each primitive is recorded
 * once for each pass it is drawn in, the software backend's records with
 * its options (draw.c, pass_1x and pass_scaled): its 1x one (none for a
 * primitive other than a fill when the 1x plane takes only fills, the
 * policy's stale tiles), then its scaled one (jbi_htri_rec, jbi_rect_rec
 * and jbi_fill_rec at scale n, jbi_hline_rec), each with a flag of its
 * pass, in one queue. Scaled records count the same 32x32 1x tiles for
 * their hazards, by the 1x pixels holding the scaled pixels they may
 * write (draw.c, rec_blocks: a triangle's spans, a line's pixels, a
 * rectangle's bounds, a fill's rectangle, wrapping), and are drawn in
 * bins of 32 x 32 scaled pixels (draw.c, "Bins"). A run of records is
 * drawn a chunk at a time, the chunk's records staged once, its 1x
 * records in one dispatch and its scaled ones in another. Each of
 * 128 invocations a bin owns four words of one row, or 64 invocations
 * own eight words each in the scaled perspective pipeline with
 * workgroup storage (draw.comp). One owner a word in either plane,
 * and no division or
 * remainder by the scale where an invocation finds its pixels (draw.comp
 * says why). The two dispatches' order is free: no record reads what
 * another of the queue writes, nor what its own other pass writes (draw.c
 * draws that primitive serially).
 * A self-sampling primitive is drawn serially, its whole 1x pass before
 * its scaled pass, as one thread of soft draws it (whose 4- and 8-bit
 * texels then come from the updated 1x plane): at once for the policy's
 * ALONE (more than one thread) and a released DRAW, and, queued above 1x
 * on one thread (the policy's queue unsplit: soft draws it in its
 * place), kept in the queue marked serial and drawn in its place at the
 * FLUSH, so that the raw planes show nothing of it before. Scaled
 * triangles step their attributes in fixed point with 40 fractional
 * bits, taking the wide route where needed (scaled.glsl).
 *
 * Checkpoints
 * -----------
 * The software backend (src/soft/soft.c, "Checkpoints") saves each tile
 * before anything since checkpoint_begin first writes it, and rollback
 * puts the saved tiles back: after it VRAM is exactly what it was when
 * the checkpoint began, both planes. The cached palette, with its key,
 * length and validity, and the stale tiles are the queue policy's
 * (jbi_policy_checkpoint_begin and _rollback), the palette's entries kept
 * and put back by PALETTE_SAVE and PALETTE_RESTORE. This backend reaches
 * the same state with whole-plane copies on the device, each plane into
 * its saved copy, recorded in command order like every other command, so
 * the barrier before each (Synchronisation) orders it with what comes
 * before and after, in its batch and across batches in flight:
 *   - begin: the policy's begin first, which flushes the queue (its FLUSH
 *     records the drawing) and then saves the cached palette (PALETTE_SAVE,
 *     pool slot to the saved area, after every SNAPSHOT before it); then
 *     VRAM is copied into the saved plane. That copy, like every command,
 *     comes after the released draws, the held snapshots and the pending
 *     load (jbi_vk_reserve, jbi_vk_cmd), so the saved plane holds all the
 *     work before begin, queued and released, and nothing after it, and
 *     no snapshot is held from before begin.
 *   - rollback: what the backend still holds is all from after begin, and
 *     every pixel it could draw is overwritten below, so it is dropped,
 *     not drawn: the records, queued or released (jbi_vk_queue_drop), the
 *     pending load and the held snapshots (which write only pool slots
 *     that the policy reads again only once it has snapshotted them anew
 *     or put the cached palette back). (The software backend draws its
 *     queue there and puts the tiles back over it, which leaves the same
 *     VRAM.) Then the policy's rollback (its flush finds nothing to draw;
 *     the cached palette back to slot 0 by PALETTE_RESTORE), and the
 *     saved plane copied back over VRAM.
 * Nothing goes through the CPU, and there is no wait or readback of the
 * checkpoint's own: the copies are recorded like any other command, so
 * only the batches' usual backpressure (opening a batch waits for the
 * device to finish its previous submission, "Batches") can wait. The
 * saved plane is written and read only by those copies, on the one
 * queue, and lives until
 * the backend is destroyed (after the device is idle, "Teardown"), so it
 * outlives every batch in flight; the saved palette's area is written only
 * by PALETTE_SAVE. A whole-plane copy (1 MiB at 1x) costs the device less
 * than soft's per-tile marks would cost the CPU on every record; above 1x
 * the scaled plane's copy is N^2 MiB each way (64 MiB at 8x), a fraction
 * of a millisecond at a GPU's copy bandwidth and the same memory as soft's
 * saved scaled VRAM, so it is copied whole too rather than tile by tile.
 * The
 * context refuses configuration while a checkpoint is active
 * (src/core/context.c), so the policy's mode does not change in between,
 * as the policy requires, and write_raw is not called then (backend.h).
 * When the device fails, begin fails and starts no checkpoint (one whose
 * save was never recorded is unwound in the policy), and a rollback whose
 * restore cannot be recorded says so; from then on the backend draws and
 * returns nothing (jbi_vk_failed).
 */
#ifndef JBI_NO_THREADS
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <pthread.h>
#endif
#endif
#include <string.h>

#include "soft/workers.h"
#include "vk/vk_state.h"

/* Test devices share each combination of force_wide, px_shared
   and short perspective spans. */
enum { PIPE_VARIANTS = 8 };

struct jbi_vk_shared {
    jbi_vk_device dev;
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout layout;
    VkPipeline pipes[PIPE_VARIANTS][JBI_VK_PIPES];
    int active;
#ifndef JBI_NO_THREADS
#ifdef _WIN32
    SRWLOCK lock;
#else
    pthread_mutex_t lock;
#endif
#endif
};

void jbi_vk_shared_lock(jbi_vk_shared *sh)
{
    if (sh == NULL)
        return;
#ifndef JBI_NO_THREADS
#ifdef _WIN32
    AcquireSRWLockExclusive(&sh->lock);
#else
    pthread_mutex_lock(&sh->lock);
#endif
#endif
}

void jbi_vk_shared_unlock(jbi_vk_shared *sh)
{
    if (sh == NULL)
        return;
#ifndef JBI_NO_THREADS
#ifdef _WIN32
    ReleaseSRWLockExclusive(&sh->lock);
#else
    pthread_mutex_unlock(&sh->lock);
#endif
#endif
}

jbi_vk_device *jbi_vk_shared_device(jbi_vk_shared *sh)
{
    return &sh->dev;
}

VkDescriptorSetLayout jbi_vk_shared_set_layout(const jbi_vk_shared *sh)
{
    return sh->set_layout;
}

VkPipelineLayout jbi_vk_shared_layout(const jbi_vk_shared *sh)
{
    return sh->layout;
}

VkPipeline *jbi_vk_shared_pipe_slot(jbi_vk_shared *sh, int variant, int pipe)
{
    return &sh->pipes[variant][pipe];
}

jbi_vk_shared *jbi_vk_shared_create(const jbi_vk_options *opt, jbi_log_fn log, void *log_user,
                                    int *result)
{
    jbi_allocator alloc = {NULL, NULL, NULL};
    jbi_vk_shared *sh = jbi_calloc(&alloc, 1, sizeof *sh);
    int r, dummy;

    if (result == NULL)
        result = &dummy;
    if (sh == NULL) {
        *result = JBI_VK_NO_MEMORY;
        return NULL;
    }
#ifndef JBI_NO_THREADS
#ifdef _WIN32
    InitializeSRWLock(&sh->lock);
#else
    if (pthread_mutex_init(&sh->lock, NULL) != 0) {
        jbi_free(&alloc, sh);
        *result = JBI_VK_NO_MEMORY;
        return NULL;
    }
#endif
#endif
    r = jbi_vk_device_open(&sh->dev, opt, &alloc, log, log_user);
    if (r == JBI_VK_OK) {
        VkResult vr = jbi_vk_layouts_create(&sh->dev, &sh->set_layout, &sh->layout);

        if (vr != VK_SUCCESS)
            r = jbi_vk_result(vr);
    }
    if (r != JBI_VK_OK) {
        if (sh->dev.device != VK_NULL_HANDLE) {
            sh->dev.vk.DestroyPipelineLayout(sh->dev.device, sh->layout, NULL);
            sh->dev.vk.DestroyDescriptorSetLayout(sh->dev.device, sh->set_layout, NULL);
        }
        jbi_vk_device_close(&sh->dev);
#if !defined(JBI_NO_THREADS) && !defined(_WIN32)
        pthread_mutex_destroy(&sh->lock);
#endif
        jbi_free(&alloc, sh);
        *result = r;
        return NULL;
    }
    *result = JBI_VK_OK;
    return sh;
}

void jbi_vk_shared_destroy(jbi_vk_shared *sh)
{
    jbi_allocator alloc = {NULL, NULL, NULL};
    int live;

    if (sh == NULL)
        return;
    jbi_vk_shared_lock(sh);
    live = sh->active;
    jbi_vk_shared_unlock(sh);
    /* If a test is exiting with live contexts still referencing the shared
       device, leave it rather than trigger validation errors on teardown. */
    if (live > 0)
        return;
    if (sh->dev.device != VK_NULL_HANDLE) {
        if (jbi_vk_device_idle(&sh->dev)) {
            const jbi_vk_fns *vk = &sh->dev.vk;
            VkDevice dev = sh->dev.device;

            for (int v = 0; v < PIPE_VARIANTS; ++v)
                for (int i = 0; i < JBI_VK_PIPES; ++i)
                    vk->DestroyPipeline(dev, sh->pipes[v][i], NULL);
            vk->DestroyPipelineLayout(dev, sh->layout, NULL);
            vk->DestroyDescriptorSetLayout(dev, sh->set_layout, NULL);
            jbi_vk_device_close(&sh->dev);
        } else {
            jbi_vk_device_abandon(&sh->dev);
        }
    }
#if !defined(JBI_NO_THREADS) && !defined(_WIN32)
    pthread_mutex_destroy(&sh->lock);
#endif
    jbi_free(&alloc, sh);
}

/* ------------------------------------------------------------------------ */
/* The queue policy's events */

/* A copy of the given regions between the backend's buffers. */
static void copy_buffer(jbi_vk *s, VkBuffer from, VkBuffer to, uint32_t n,
                        const VkBufferCopy *regions)
{
    VkCommandBuffer c;
    VkDeviceSize bytes = 0;
    uint32_t off;

    /* work: a unit a pixel, two bytes (draw.c, "Work"); a plane is copied
       in bands (copy_plane) */
    for (uint32_t i = 0; i < n; ++i)
        bytes += regions[i].size;
    if (!jbi_vk_reserve_work(s, 0, bytes / 2 * JBI_VK_WORK_MOVE, &off))
        return;
    c = jbi_vk_cmd(s);
    if (c == VK_NULL_HANDLE)
        return;
    s->dev.vk.CmdCopyBuffer(c, from, to, n, regions);
    ++s->copies;
}

/* n pool entries from entry `from` to entry `to`, not overlapping. */
static void pool_copy(jbi_vk *s, int from, int to, int n)
{
    VkBufferCopy r;

    r.srcOffset = (VkDeviceSize)from * 2;
    r.dstOffset = (VkDeviceSize)to * 2;
    r.size = (VkDeviceSize)n * 2;
    copy_buffer(s, s->pool.buf, s->pool.buf, 1, &r);
}

/* Draw the held records first if they may read the pool entries
   the snapshot will overwrite, or write any tile of its CLUT. */
static int queue_meets_snapshot(const jbi_vk *s, const jbi_policy_event *e)
{
    if (e->slot < s->pool_hi && e->slot + e->n > s->pool_lo)
        return 1;
    return jbi_tiles_meet_row(&s->queue_writes, e->x, e->y, e->n);
}

/*
 * The CLUT's n entries out of VRAM into slot..slot + n - 1, wrapping at
 * x = 1024 after `first` ("Palettes"): held with the snapshots before it
 * where it joins them, else after recording those. Ahead of the released
 * records where they allow it ("Palettes ahead"), which stay released, to
 * be drawn before the next command; a submission the reservation makes
 * then leaves them held (released is clear meanwhile), and they are drawn
 * in the next batch, after this snapshot, while the snapshots held before
 * it go into the batch whose staging holds them. Otherwise the reservation
 * draws them first, as for any command.
 */
static void snapshot(jbi_vk *s, const jbi_policy_event *e)
{
    jbi_vk_snaps *h = &s->snaps;
    uint32_t lo = (uint32_t)e->slot >> 1, hi = ((uint32_t)(e->slot + e->n) + 1) >> 1, off, *d;
    int ahead = s->released && !queue_meets_snapshot(s, e);

    /* A pending load came before it, and may write its CLUT. */
    if (s->load.active)
        jbi_vk_emit_load(s);
    if (ahead)
        s->released = 0; /* not drawn first by jbi_vk_reserve_work */
    /* work: a unit an entry (draw.c, "Work") */
    if (jbi_vk_reserve_work(s, JBI_VK_SNAP_WORDS * 4, (uint64_t)e->n * JBI_VK_WORK_MOVE, &off)) {
        /* One held with others must write no pool word they write (the
           span of theirs, lo..hi - 1), as a dispatch's workgroups write in
           any order, and its entry must follow theirs in the same staging;
           else they go first. */
        if (h->count > 0 && (h->count == JBI_VK_SNAPS_MAX || (lo < h->hi && hi > h->lo) ||
                             off / 4 != h->at + (uint32_t)h->count * JBI_VK_SNAP_WORDS))
            jbi_vk_emit_snapshots(s);
        if (!s->failed) {
            d = jbi_vk_staged(s, off);
            d[0] = (uint32_t)e->slot;
            d[1] = (uint32_t)e->n;
            d[2] = (uint32_t)e->x | (uint32_t)e->y << 16;
            d[3] = (uint32_t)e->first;
            if (h->count == 0) {
                h->at = off / 4;
                h->lo = lo;
                h->hi = hi;
            } else {
                h->lo = lo < h->lo ? lo : h->lo;
                h->hi = hi > h->hi ? hi : h->hi;
            }
            ++h->count;
            ++s->snapshots;
        }
    }
    if (ahead)
        s->released = s->nrecs > 0;
}

void jbi_vk_low_palette(jbi_vk *s, int slot, int n)
{
    /* Before the policy restarts the pool. The 1x records will
       address the copy by the same offsets (draw.c, palette_at). */
    pool_copy(s, 0, slot, n);
}

static void vk_event(void *user, const jbi_policy_event *e)
{
    jbi_vk *s = user;

    switch (e->kind) {
    case JBI_POLICY_QUEUE:
        /* Draws released before a change of mode come first. */
        if (s->released)
            jbi_vk_draw_queue(s);
        if (s->scale > 1 && s->policy.exact_1x && !s->zpaused)
            jbi_vk_hold(s, e->prim, e->slot);
        else
            jbi_vk_queue_add(s, e->prim, e->slot, 0);
        break;
    case JBI_POLICY_FLUSH:
        if (s->low.queued)
            jbi_vk_release_high(s);
        else
            jbi_vk_draw_queue(s);
        jbi_vk_forget_opacity(s, e->tiles);
        break;
    case JBI_POLICY_ALONE:
        /* Sampling its own pixels: drawn serially, after anything
           released (the policy's queue is empty). */
        jbi_vk_finish_low(s);
        jbi_vk_draw_alone(s, e->prim, e->slot);
        jbi_vk_forget_opacity(s, e->tiles);
        break;
    case JBI_POLICY_DRAW:
        /* Released at once, drawn before anything else is recorded
           (batch.c) but a SNAPSHOT they allow ahead ("Palettes ahead"),
           with the DRAWs after it in one dispatch where their tiles allow
           (draw.c). */
        jbi_vk_queue_add(s, e->prim, e->slot, 1);
        s->released = s->nrecs > 0;
        if (s->nrecs == JBI_VK_QUEUE_MAX)
            jbi_vk_draw_queue(s);
        break;
    case JBI_POLICY_SNAPSHOT:
        jbi_vk_low_access(s, e->x, e->y, e->n, 1, 0);
        snapshot(s, e);
        /* Captured after any preceding draws. A later write may
           leave the captured palette different from VRAM. */
        if (e->slot != s->opaque.end)
            s->opaque.fresh = e->slot;
        s->opaque.end = e->slot + e->n;
        break;
    case JBI_POLICY_PALETTE_MOVE:
        s->opaque.fresh = s->opaque.end = 0;
        pool_copy(s, e->from, JBI_VK_POOL_SCRATCH, e->n);
        pool_copy(s, JBI_VK_POOL_SCRATCH, e->slot, e->n);
        break;
    case JBI_POLICY_PALETTE_SAVE:
        pool_copy(s, e->slot, JBI_VK_POOL_SAVED, e->n);
        break;
    case JBI_POLICY_PALETTE_RESTORE:
        s->opaque.fresh = s->opaque.end = 0;
        pool_copy(s, JBI_VK_POOL_SAVED, e->slot, e->n);
        break;
    case JBI_POLICY_RESOLVE:
        /* After the queue is drawn (the policy flushes first). */
        jbi_vk_scaled_resolve(s, e->tiles);
        jbi_vk_forget_opacity(s, e->tiles);
        break;
    default: /* STALE: only the policy keeps stale tiles */
        break;
    }
}

/* ------------------------------------------------------------------------ */
/* Checkpoints ("Checkpoints" above) */

/* A whole plane copied from one buffer to another, bytes long (a
   multiple of BAND), in bands of BAND bytes, as many a copy as a
   submission has room for: an 8x plane is 64 MiB, 2^25 units of work. */
enum { BAND = 64 << 10 };

static void copy_plane(jbi_vk *s, VkBuffer from, VkBuffer to, VkDeviceSize bytes)
{
    uint32_t bands = (uint32_t)(bytes / BAND);

    for (uint32_t i = 0; i < bands && !s->failed;) {
        uint32_t n = jbi_vk_pieces(s, (uint64_t)BAND / 2 * JBI_VK_WORK_MOVE, bands - i);
        VkBufferCopy part;

        if (n == 0)
            return;
        part.srcOffset = (VkDeviceSize)i * BAND;
        part.dstOffset = part.srcOffset;
        part.size = (VkDeviceSize)n * BAND;
        copy_buffer(s, from, to, 1, &part);
        i += n;
    }
}
_Static_assert(JBI_VK_VRAM_BYTES % BAND == 0, "planes are whole bands");

/* A saved plane of bytes, unless there is one: 1 if there is. */
static int saved_plane(jbi_vk *s, jbi_vk_buffer *b, VkDeviceSize bytes)
{
    return b->buf != VK_NULL_HANDLE ||
           jbi_vk_buffer_create(&s->dev, b, bytes,
                                VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == JBI_VK_OK;
}

static int vk_checkpoint_begin(jbi_backend *b)
{
    jbi_vk *s = (jbi_vk *)b;

    /* A failed device saves nothing; otherwise only the saved planes'
       memory can fail, and before anything starts, as in soft. The scaled
       one is made at this scale (a configure to another lets it go:
       scaled.c). */
    if (s->failed)
        return 0;
    if (!saved_plane(s, &s->saved, JBI_VK_VRAM_BYTES) ||
        (s->scale > 1 && !saved_plane(s, &s->hsaved, jbi_vk_plane_bytes(s->scale)))) {
        jbi_vk_log(&s->dev, "jitterbug: no Vulkan memory for a checkpoint");
        return 0;
    }
    jbi_policy_checkpoint_begin(&s->policy);
    jbi_vk_finish_low(s);
    copy_plane(s, s->vram.buf, s->saved.buf, JBI_VK_VRAM_BYTES);
    if (s->scale > 1)
        copy_plane(s, s->hvram.buf, s->hsaved.buf, jbi_vk_plane_bytes(s->scale));
    if (s->failed) {
        /* The device failed in the flush, the palette's save or the copy:
           nothing was saved, so no checkpoint begins. The policy's is
           unwound (its state is still begin's; the events it emits go
           nowhere on a failed device) and the context marks none. */
        jbi_policy_checkpoint_rollback(&s->policy);
        jbi_vk_log(&s->dev, "jitterbug: the Vulkan device failed; no checkpoint begun");
        return 0;
    }
    /* No depth written until the rollback (backend.h, depth), after what
       came before it, a pending load too (recorded by the copies above). */
    s->zpaused = 1;
    return 1;
}

static void vk_checkpoint_rollback(jbi_backend *b)
{
    jbi_vk *s = (jbi_vk *)b;

    jbi_vk_queue_drop(s);
    s->load.active = 0;
    s->snaps.count = 0;
    jbi_policy_checkpoint_rollback(&s->policy);
    copy_plane(s, s->saved.buf, s->vram.buf, JBI_VK_VRAM_BYTES);
    if (s->scale > 1)
        copy_plane(s, s->hsaved.buf, s->hvram.buf, jbi_vk_plane_bytes(s->scale));
    if (s->failed)
        jbi_vk_log(&s->dev, "jitterbug: the Vulkan device failed; the checkpoint was not "
                            "rolled back");
    memset(&s->opaque, 0, sizeof s->opaque);
    s->zpaused = 0;
}

/* ------------------------------------------------------------------------ */
/* The backend operations */

/* The rasterising threads the software backend would report for the
   request: the Vulkan backend has none of its own, but reports the same
   count so that a context answers alike on either (soft/workers.h). */
static int threads_for(int threads)
{
    return jbi_pool_can_grow() ? jbi_threads_wanted(threads) : 1;
}

/* The policy's mode, as the software backend sets it for the same
   configuration (src/soft/soft.c, set_mode): no queue with one thread at
   1x, a queue above 1x or with more threads, split between threads with
   more, and the scaled plane above 1x. Only with nothing queued (after a
   flush or a configure). */
static void set_mode(jbi_vk *s)
{
    jbi_policy_set_mode(&s->policy, s->threads > 1 || s->scale > 1 ? JBI_VK_QUEUE_MAX : 0,
                        s->threads > 1, s->scale > 1);
}

static void vk_submit(jbi_backend *b, const jbi_prim *p)
{
    jbi_vk *s = (jbi_vk *)b;

    /* Every primitive goes to the policy, so that its CLUT cache,
       snapshots, hazards, stale tiles and flushes stay the software
       backend's; one this version would not draw is counted (none:
       "Drawing"; a rectangle for phantom_rects, vk.h). */
    if (!jbi_vk_draws(p) || (s->phantom_rects && p->kind == JBI_PRIM_RECT))
        ++s->unsupported;
    jbi_policy_submit(&s->policy, p);
}

static void vk_flush(jbi_backend *b)
{
    jbi_vk *s = (jbi_vk *)b;

    jbi_policy_flush(&s->policy);
    jbi_vk_finish_clear(s);
    jbi_vk_submit(s);
}

/* ------------------------------------------------------------------------ */
/*
 * Depth
 * -----
 * Depth export (backend.h, depth; src/raster/depth.h): a plane of the
 * window's columns (zwin 1x pixels, at the scale) by all of the plane's
 * rows, a binary32's bits a pixel, which the pass displayed's draw.comp
 * dispatches write (their DEPTH pipelines: draw.c, draw_pipe) and loads
 * and copies into the plane displayed (load.comp, copy.comp,
 * copy_rows.comp: +INFINITY), and nothing reads but a depth scanout
 * (transfer.c). It lives in the pool's buffer after scratch
 * (JBI_VK_DEPTH_AT), so that every shader still binds four storage
 * buffers: that buffer is made again, larger, when depth export is turned
 * on and at each change of scale while it is on (pool_resize), its
 * entries and scratch copied over, the plane filled with +INFINITY, and
 * smaller again when it is turned off; the queue's room for records'
 * depth parts likewise (draw.c, jbi_vk_queue_depth), so that with it off
 * nothing is allocated for it. The whole buffer is one binding,
 * so it must fit maxStorageBufferRange: a plane that would not is refused
 * as unsupported (a W of 1024 at 8x is 128 MiB, past the 2^27 every device
 * has, with the entries; 320 at 8x is 40 MiB).
 */

/* The pool's buffer's size with a plane of zwin columns at scale n. */
static VkDeviceSize pool_size(int zwin, int n)
{
    return (VkDeviceSize)JBI_VK_DEPTH_AT +
           (VkDeviceSize)zwin * n * (VkDeviceSize)JBI_VRAM_H * n * 4;
}

/* A pool buffer for a plane of zwin columns at scale n (0: none) made into
   *fresh, nothing else changed: JBI_CREATE_OK, or why not (a limit or the
   driver: JBI_CREATE_UNSUPPORTED; memory: JBI_CREATE_NO_MEMORY). */
static int pool_make(jbi_vk *s, int zwin, int n, jbi_vk_buffer *fresh)
{
    const VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                     VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                     VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkDeviceSize size = pool_size(zwin, n);
    int r;

    memset(fresh, 0, sizeof *fresh);
    if (s->failed)
        return JBI_CREATE_UNSUPPORTED;
    if (size > s->dev.props.limits.maxStorageBufferRange) {
        jbi_vk_log(&s->dev,
                   "jitterbug: a depth plane %d wide at %dx is more than the device's storage "
                   "buffers hold (%u bytes with the palettes)",
                   zwin, n, (unsigned)s->dev.props.limits.maxStorageBufferRange);
        return JBI_CREATE_UNSUPPORTED;
    }
    r = jbi_vk_buffer_create(&s->dev, fresh, size, usage, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (r != JBI_VK_OK) {
        jbi_vk_log(&s->dev, "jitterbug: %s for a depth plane at %dx",
                   r == JBI_VK_NO_MEMORY ? "no memory" : "the Vulkan driver refused the buffer",
                   n);
        return r == JBI_VK_NO_MEMORY ? JBI_CREATE_NO_MEMORY : JBI_CREATE_UNSUPPORTED;
    }
    return JBI_CREATE_OK;
}

/* A pool buffer from pool_make, for a plane of zwin columns, put in the
   old one's place: its entries and scratch copied from the old one, the
   plane all +INFINITY. Fails only once the device has failed
   (JBI_CREATE_UNSUPPORTED), the fresh buffer gone and the old one kept.
   Waits for the device; only with nothing queued. */
static int pool_commit(jbi_vk *s, jbi_vk_buffer *fresh, int zwin)
{
    VkBufferCopy head;
    VkCommandBuffer c;
    uint32_t off;

    /* After everything recorded so far (the policy's events, released
       draws), in order: the old buffer's head copied, the plane filled. */
    if (!jbi_vk_reserve(s, 0, &off) || (c = jbi_vk_cmd(s)) == VK_NULL_HANDLE) {
        jbi_vk_buffer_destroy(&s->dev, fresh);
        return JBI_CREATE_UNSUPPORTED;
    }
    head.srcOffset = 0;
    head.dstOffset = 0;
    head.size = JBI_VK_DEPTH_AT;
    s->dev.vk.CmdCopyBuffer(c, s->pool.buf, fresh->buf, 1, &head);
    if (fresh->size > JBI_VK_DEPTH_AT)
        s->dev.vk.CmdFillBuffer(c, fresh->buf, JBI_VK_DEPTH_AT, fresh->size - JBI_VK_DEPTH_AT,
                                0x7f800000u);
    ++s->copies;
    s->barrier_due = 1;
    /* The old buffer, and the descriptor sets that name it, only once
       nothing in flight uses them. */
    jbi_vk_finish(s);
    if (s->failed) {
        jbi_vk_buffer_destroy(&s->dev, fresh);
        return JBI_CREATE_UNSUPPORTED;
    }
    jbi_vk_buffer_destroy(&s->dev, &s->pool);
    s->pool = *fresh;
    s->zwin = zwin;
    jbi_vk_batches_bind(s);
    return JBI_CREATE_OK;
}

/* Both: the pool's buffer for a plane of zwin columns at scale n (0:
   none), JBI_CREATE_OK or why not with nothing changed. */
static int pool_resize(jbi_vk *s, int zwin, int n)
{
    jbi_vk_buffer fresh;
    int r = pool_make(s, zwin, n, &fresh);

    return r == JBI_CREATE_OK ? pool_commit(s, &fresh, zwin) : r;
}

static int vk_depth(jbi_backend *b, int width)
{
    jbi_vk *s = (jbi_vk *)b;
    int r;

    if (s->failed)
        return JBI_CREATE_UNSUPPORTED;
    /* Everything queued drawn as it was sent (without depth, or with). */
    jbi_policy_flush(&s->policy);
    jbi_vk_finish_low(s);
    jbi_vk_draw_queue(s);
    if (s->failed) /* lost while drawing what was queued */
        return JBI_CREATE_UNSUPPORTED;
    if (width > 0 && pool_size(width, s->scale) > s->dev.props.limits.maxStorageBufferRange)
        return pool_resize(s, width, s->scale); /* refused there, logged */
    if (width > 0) {
        r = jbi_vk_pipelines_depth(s, s->scale > 1);
        if (r != JBI_VK_OK)
            return r == JBI_VK_NO_MEMORY ? JBI_CREATE_NO_MEMORY : JBI_CREATE_UNSUPPORTED;
        /* the queue's room for records with depth parts (draw.c) */
        if (jbi_vk_queue_depth(s, 1) != JBI_VK_OK)
            return JBI_CREATE_NO_MEMORY;
    }
    r = pool_resize(s, width > 0 ? width : 0, s->scale);
    /* The room as depth export now is (nothing is queued): without depth
       parts once it is off, or was refused. */
    (void)jbi_vk_queue_depth(s, s->zwin > 0);
    return r;
}

/* As soft_configure: everything queued drawn and every stale tile filled
   in (the policy's configure, with the scaled plane in use), then the
   scaled plane made again from the 1x one at the new scale, or the old
   scale kept when there is no memory for it ("The scaled plane"); with
   depth export on, its plane at the new scale too ("Depth"). Everything
   the new scale needs is made before anything changes (the depth plane's
   pool buffer, then the scaled plane and its pipelines), so that a scale
   refused leaves the old one's picture and depths as they were. */
static int vk_configure(jbi_backend *b, int scale, int dither, int threads)
{
    jbi_vk *s = (jbi_vk *)b;
    int old = s->scale, want = scale < 1 ? 1 : scale > JBI_MAX_SCALE ? JBI_MAX_SCALE : scale;

    jbi_policy_configure(&s->policy);
    memset(&s->opaque, 0, sizeof s->opaque);
    jbi_vk_finish_low(s);
    s->threads = threads_for(threads);
    s->dither = dither;
    if (s->zwin > 0 && want != old) {
        jbi_vk_buffer fresh;
        int r = pool_make(s, s->zwin, want, &fresh);

        if (r != JBI_CREATE_OK) {
            s->base.refused = r;
            jbi_vk_log(&s->dev, "jitterbug: no depth plane for %dx; drawing at %dx", want, old);
            set_mode(s);
            return old;
        }
        scale = jbi_vk_scaled_set(s, want);
        if (scale != want) {
            /* refused there, nothing changed (logged, refused set) */
            jbi_vk_buffer_destroy(&s->dev, &fresh);
        } else if (pool_commit(s, &fresh, s->zwin) != JBI_CREATE_OK) {
            /* The device failed (jbi_vk_failed): nothing is drawn from now
               on, and no depth is written or read, the old plane too small
               for the new scale. */
            s->zwin = 0;
        }
        set_mode(s);
        return scale;
    }
    scale = jbi_vk_scaled_set(s, scale);
    set_mode(s);
    return scale;
}

static int vk_threads(const jbi_backend *b)
{
    return ((const jbi_vk *)b)->threads;
}

static int vk_set_threads(jbi_backend *b, int threads)
{
    jbi_vk *s = (jbi_vk *)b;

    jbi_policy_flush(&s->policy);
    s->threads = threads_for(threads);
    set_mode(s);
    return s->threads;
}

static void vk_set_exact_1x(jbi_backend *b, int exact)
{
    jbi_policy_set_exact_1x(&((jbi_vk *)b)->policy, exact);
    jbi_vk_finish_low((jbi_vk *)b);
}

static void vk_set_clut_cache(jbi_backend *b, int on)
{
    jbi_policy_set_clut_cache(&((jbi_vk *)b)->policy, on);
}

static void vk_clear_cache(jbi_backend *b)
{
    jbi_policy_clear_cache(&((jbi_vk *)b)->policy);
}

/* Everything the device holds, in the reverse order of creation; each
   step is harmless on what was never created. Only once the device is
   idle ("Teardown" above); otherwise it is all abandoned. The backend's
   own memory goes either way: the driver keeps no pointer into it once
   the messenger is gone. */
static void release(jbi_vk *s)
{
    jbi_allocator alloc = s->alloc;

    if (s->shared != NULL) {
        int idle = 1;

        if (s->dev.device != VK_NULL_HANDLE) {
            int wait_dev;

            jbi_vk_shared_lock(s->shared);
            wait_dev = s->failed || s->shared->active <= 1;
            if (wait_dev)
                idle = jbi_vk_device_idle(&s->dev);
            jbi_vk_shared_unlock(s->shared);
            if (!wait_dev && s->timeline != VK_NULL_HANDLE && s->submitted > s->waited) {
                VkSemaphoreWaitInfo info;

                memset(&info, 0, sizeof info);
                info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
                info.semaphoreCount = 1;
                info.pSemaphores = &s->timeline;
                info.pValues = &s->submitted;
                idle = s->dev.vk.WaitSemaphores(s->dev.device, &info, UINT64_MAX) == VK_SUCCESS;
            }
            if (idle) {
                jbi_vk_pipelines_destroy(s);
                jbi_vk_batches_destroy(s);
                jbi_vk_buffer_destroy(&s->dev, &s->hsaved);
                jbi_vk_buffer_destroy(&s->dev, &s->hvram);
                jbi_vk_buffer_destroy(&s->dev, &s->saved);
                jbi_vk_buffer_destroy(&s->dev, &s->marks);
                jbi_vk_buffer_destroy(&s->dev, &s->readback);
                jbi_vk_buffer_destroy(&s->dev, &s->pool);
                jbi_vk_buffer_destroy(&s->dev, &s->vram);
            }
        }
        jbi_vk_shared_lock(s->shared);
        --s->shared->active;
        jbi_vk_shared_unlock(s->shared);
        jbi_vk_queue_free(s);
        jbi_free(&alloc, s);
        return;
    }

    if (s->dev.device != VK_NULL_HANDLE && !jbi_vk_device_idle(&s->dev)) {
        jbi_vk_device_abandon(&s->dev);
    } else {
        if (s->dev.device != VK_NULL_HANDLE) {
            jbi_vk_pipelines_destroy(s);
            if (s->pipe_cache != VK_NULL_HANDLE) {
                s->dev.vk.DestroyPipelineCache(s->dev.device, s->pipe_cache, NULL);
                s->pipe_cache = VK_NULL_HANDLE;
            }
            jbi_vk_batches_destroy(s);
            jbi_vk_buffer_destroy(&s->dev, &s->hsaved);
            jbi_vk_buffer_destroy(&s->dev, &s->hvram);
            jbi_vk_buffer_destroy(&s->dev, &s->saved);
            jbi_vk_buffer_destroy(&s->dev, &s->marks);
            jbi_vk_buffer_destroy(&s->dev, &s->readback);
            jbi_vk_buffer_destroy(&s->dev, &s->pool);
            jbi_vk_buffer_destroy(&s->dev, &s->vram);
        }
        jbi_vk_device_close(&s->dev);
    }
    jbi_vk_queue_free(s);
    jbi_free(&alloc, s);
}

static void vk_destroy(jbi_backend *b)
{
    jbi_vk *s = (jbi_vk *)b;

    jbi_policy_flush(&s->policy);
    jbi_vk_finish_clear(s);
    jbi_vk_finish(s);
    release(s);
}

/* ------------------------------------------------------------------------ */
/* The test-only operations (backend.h), with the software backend's
   semantics: the raw planes as the released work left them, which here
   means what has been recorded, run; nothing queued is drawn. */

static int test_plane_size(const jbi_backend *b, int plane, int *width, int *height)
{
    const jbi_vk *s = (const jbi_vk *)b;
    int n = plane == JBI_PLANE_1X ? 1 : s->scale > 1 ? s->scale : 0;

    *width = JBI_VRAM_W * n;
    *height = JBI_VRAM_H * n;
    return n != 0;
}

static void test_read_raw(jbi_backend *b, int plane, int x, int y, int w, int h, uint16_t *dst)
{
    jbi_vk_read_raw((jbi_vk *)b, plane, x, y, w, h, dst);
}

static void test_write_raw(jbi_backend *b, int plane, int x, int y, int w, int h,
                           const uint16_t *src)
{
    jbi_vk_write_raw((jbi_vk *)b, plane, x, y, w, h, src);
}

/* VRAM_GET, LOWRES_RESOLVE, LOWRES_MARK: the policy calls backend.h names,
   whose events the sink carries out (RESOLVE: "The scaled plane"; at 1x
   nothing is ever stale, so only resolve's flush draws anything). */
static void test_resolve(jbi_backend *b)
{
    jbi_vk *s = (jbi_vk *)b;

    jbi_policy_flush(&s->policy);
    jbi_policy_resolve(&s->policy, 0, 0, JBI_VRAM_W, JBI_VRAM_H);
    jbi_vk_finish_low(s);
}

static void test_lowres_resolve(jbi_backend *b, int x, int y, int w, int h)
{
    jbi_policy_resolve(&((jbi_vk *)b)->policy, x, y, w, h);
}

static void test_lowres_mark(jbi_backend *b, int x, int y, int w, int h)
{
    jbi_policy_mark_stale(&((jbi_vk *)b)->policy, x, y, w, h);
}

/* HIRES_REPLICATE: the scaled plane from the 1x one, after the released
   work (nothing queued is drawn first, and stale marks stay); nothing at
   1x, as in soft. */
static void test_replicate(jbi_backend *b)
{
    jbi_vk *s = (jbi_vk *)b;

    jbi_vk_finish_low(s);
    jbi_vk_scaled_replicate(s);
    memset(&s->opaque, 0, sizeof s->opaque);
}

static void test_depth_size(const jbi_backend *b, int *width, int *height)
{
    const jbi_vk *s = (const jbi_vk *)b;

    *width = s->zwin * s->scale;
    *height = s->zwin > 0 ? JBI_VRAM_H * s->scale : 0;
}

static void test_read_depth(jbi_backend *b, int x, int y, int w, int h, uint32_t *dst)
{
    jbi_vk_read_depth((jbi_vk *)b, x, y, w, h, dst);
}

static void test_persp_spans(const jbi_backend *b, int *span, int *span_1x)
{
    const jbi_vk *s = (const jbi_vk *)b;

    *span = s->persp_span;
    *span_1x = s->persp_span_1x;
}

/* A span from the configuration, or its default (as the software backend
   takes them). */
static int span_or(int span, int fallback)
{
    return span >= 1 && span <= JBI_PERSP_SPAN_MAX ? span : fallback;
}

/* VRAM and the pool zero, as the software backend's start (the scaled
   plane is made from VRAM at configure). */
static void clear_all(jbi_vk *s)
{
    VkCommandBuffer c;
    uint32_t off;

    if (!jbi_vk_reserve(s, 0, &off))
        return;
    c = jbi_vk_cmd(s);
    if (c == VK_NULL_HANDLE)
        return;
    s->dev.vk.CmdFillBuffer(c, s->vram.buf, 0, VK_WHOLE_SIZE, 0);
    s->dev.vk.CmdFillBuffer(c, s->pool.buf, 0, VK_WHOLE_SIZE, 0);
    s->copies += 2;
}

/*
 * The readback buffer's marks (transfer.c, "the mark"; batch.c, "Marks"),
 * zeroed by the host before anything runs on the device, and flushed:
 * new memory may hold anything, the values the first readback and each
 * batch's first submission write among them (stale, for tests: what
 * jbi_vk_options.stale_marks puts there first). The device writes them
 * from then on, each a value only its own command's run writes.
 */
static int marks_zero(jbi_vk *s, int stale)
{
    uint32_t *m = s->marks.map;
    VkResult r;

    if (stale) {
        m[JBI_VK_READBACK_MARK / 4] = 1;
        for (uint32_t k = 0; k < JBI_VK_BATCHES; ++k)
            m[(JBI_VK_BATCH_MARKS + JBI_VK_MARK_SLOT * k) / 4] = k + 1;
    }
    memset(m, 0, JBI_VK_MARKS_BYTES);
    r = jbi_vk_buffer_flush(&s->dev, &s->marks, 0, JBI_VK_MARKS_BYTES);
    return r == VK_SUCCESS ? JBI_VK_OK : jbi_vk_result(r);
}

jbi_backend *jbi_vk_create(const jbi_config *cfg, const jbi_vk_options *opt, int *scale,
                           int *result)
{
    const VkBufferUsageFlags plane = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                     VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                     VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    jbi_vk *s = jbi_calloc(&cfg->alloc, 1, sizeof *s);
    int r = JBI_VK_NO_MEMORY, dummy;
    jbi_vk_options named;

    if (result == NULL)
        result = &dummy;
    /* The device the configuration names (jb_config.backend_device), where
       the options name none: over JB_VULKAN_DEVICE ("Choosing the
       device", vk.h). Only jbi_vk_device_open reads it. */
    if (cfg->backend_device != NULL && cfg->backend_device[0] != '\0' &&
        (opt == NULL || opt->device == NULL)) {
        if (opt != NULL)
            named = *opt;
        else
            memset(&named, 0, sizeof named);
        named.device = cfg->backend_device;
        opt = &named;
    }
    *result = JBI_VK_NO_MEMORY;
    if (s == NULL)
        return NULL;
    s->alloc = cfg->alloc;
    s->phantom_rects = opt != NULL && opt->phantom_rects;
    s->force_wide = opt != NULL && opt->force_wide;
    s->px_shared = opt != NULL && opt->px_shared;
    s->no_depth_share = opt != NULL && opt->no_depth_share;
    s->drop_readbacks = opt != NULL && opt->drop_readbacks;
    s->readback_fixed = opt != NULL && opt->readback_fixed;
    s->batch_work = opt != NULL && opt->batch_work > 0 ? (uint64_t)opt->batch_work
                                                       : (uint64_t)JBI_VK_BATCH_WORK;
    r = jbi_vk_queue_alloc(s);
    if (r == JBI_VK_OK) {
        if (opt != NULL && opt->shared != NULL) {
            s->shared = opt->shared;
            s->dev = opt->shared->dev;
            s->dev.messenger = VK_NULL_HANDLE;
            s->dev.log = cfg->log;
            s->dev.log_user = cfg->log_user;
            jbi_vk_shared_lock(s->shared);
            ++s->shared->active;
            jbi_vk_shared_unlock(s->shared);
            r = jbi_vk_device_faults(&s->dev, opt);
        } else {
            r = jbi_vk_device_open(&s->dev, opt, &s->alloc, cfg->log, cfg->log_user);
        }
    }
    if (r == JBI_VK_OK && opt != NULL && opt->check_sync) {
        /* Tests: every host-visible buffer taken for not coherent, in the
           largest atoms there are, each range checked (batch.c). */
        s->dev.noncoherent = 1;
        s->dev.atom_min = 256; /* Vulkan's largest nonCoherentAtomSize */
        s->dev.sync_check = jbi_vk_sync_check;
        s->dev.sync_user = s;
    }
    if (r == JBI_VK_OK)
        r = jbi_vk_plane_create(&s->dev, &s->vram, JBI_VK_VRAM_BYTES, plane, 1);
    if (r == JBI_VK_OK)
        r = jbi_vk_buffer_create(&s->dev, &s->pool, JBI_VK_POOL_BYTES, plane, 0,
                                 VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (r == JBI_VK_OK)
        r = jbi_vk_readback_create(s);
    if (r == JBI_VK_OK)
        r = jbi_vk_buffer_create(&s->dev, &s->marks, JBI_VK_MARKS_BYTES,
                                 VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                                 VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (r == JBI_VK_OK)
        r = marks_zero(s, opt != NULL && opt->stale_marks);
    if (r == JBI_VK_OK && cfg->scale > 1 &&
        !jbi_vk_plane_fits(s, cfg->scale > JBI_MAX_SCALE ? JBI_MAX_SCALE : cfg->scale)) {
        /* A device limit, not memory: refused, where configure later
           keeps its scale ("The scaled plane"). */
        jbi_vk_log(&s->dev, "jitterbug: a %dx scaled VRAM is more than the device's storage "
                            "buffers hold", cfg->scale);
        r = JBI_VK_UNSUPPORTED;
    }
    if (r == JBI_VK_OK)
        r = jbi_vk_batches_create(s);
    if (r == JBI_VK_OK && s->shared == NULL) {
        VkPipelineCacheCreateInfo cache_info;
        VkResult cr;

        memset(&cache_info, 0, sizeof cache_info);
        cache_info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
        if (opt != NULL && opt->pipeline_cache != NULL && opt->pipeline_cache_size > 0) {
            cache_info.initialDataSize = opt->pipeline_cache_size;
            cache_info.pInitialData = opt->pipeline_cache;
        }
        cr = JBI_VK_TRY(&s->dev, CreatePipelineCache, s->dev.device, &cache_info, NULL,
                        &s->pipe_cache);
        if (cr != VK_SUCCESS) {
            s->pipe_cache = VK_NULL_HANDLE;
            jbi_vk_log(&s->dev, "jitterbug: vkCreatePipelineCache failed (%d)", (int)cr);
            /* Caching is optional: keep going uncached on driver-level
               refusals (e.g. MoltenVK built without cache serialisation),
               while propagating genuine OOM or device loss. */
            if (cr == VK_ERROR_OUT_OF_HOST_MEMORY || cr == VK_ERROR_OUT_OF_DEVICE_MEMORY ||
                cr == VK_ERROR_DEVICE_LOST)
                r = jbi_vk_result(cr);
        }
    }
    /* Read by the pipelines' constants (shaders.c, short_span). */
    s->persp_span = span_or(cfg->persp_span, JBI_PERSP_SPAN);
    s->persp_span_1x = span_or(cfg->persp_span_1x, JBI_PERSP_SPAN_1X);
    if (r == JBI_VK_OK)
        r = jbi_vk_pipelines_create(s, cfg->scale > 1);
    if (r != JBI_VK_OK) {
        release(s);
        *result = r;
        return NULL;
    }
    s->base.destroy = vk_destroy;
    s->base.configure = vk_configure;
    s->base.threads = vk_threads;
    s->base.set_threads = vk_set_threads;
    s->base.set_exact_1x = vk_set_exact_1x;
    s->base.set_clut_cache = vk_set_clut_cache;
    s->base.clear_cache = vk_clear_cache;
    s->base.submit = vk_submit;
    s->base.fill = jbi_vk_op_fill;
    s->base.load = jbi_vk_op_load;
    s->base.store = jbi_vk_op_store;
    s->base.store_1x = jbi_vk_op_store_1x;
    s->base.copy = jbi_vk_op_copy;
    s->base.flush = vk_flush;
    s->base.checkpoint_begin = vk_checkpoint_begin;
    s->base.checkpoint_rollback = vk_checkpoint_rollback;
    s->base.scanout = jbi_vk_op_scanout;
    s->base.scanout_rgba = jbi_vk_op_scanout_rgba;
    s->base.frame_submit = jbi_vk_op_frame_submit;
    s->base.frame_ready = jbi_vk_op_frame_ready;
    s->base.frame_collect = jbi_vk_op_frame_collect;
    s->base.depth = vk_depth;
    s->base.depth_scanout = jbi_vk_op_depth_scanout;
    s->test.plane_size = test_plane_size;
    s->test.read_raw = test_read_raw;
    s->test.write_raw = test_write_raw;
    s->test.resolve = test_resolve;
    s->test.lowres_resolve = test_lowres_resolve;
    s->test.lowres_mark = test_lowres_mark;
    s->test.replicate = test_replicate;
    s->test.persp_spans = test_persp_spans;
    s->test.depth_size = test_depth_size;
    s->test.read_depth = test_read_depth;
    s->base.test = &s->test;
    s->base.kind = JBI_BACKEND_VULKAN;
    s->base.device = s->dev.props.deviceName;
    /* Cannot fail: the pool is large enough (vk_state.h). */
    (void)jbi_policy_init(&s->policy, JBI_VK_POOL, cfg->exact_1x, vk_event, s);
    s->threads = 1;
    s->dither = -1;
    s->scale = 1;
    /* VRAM zero, then the configuration, whose scaled plane is made from
       it. The first work, run to the end here, so that a device that
       cannot begin, submit or finish it fails creation, with the reason,
       rather than hand back a backend already stopped. Without memory for
       the scaled plane the backend runs at 1x, as soft does, which *scale
       says (jb_create reports it as out of memory). */
    clear_all(s);
    *scale = vk_configure(&s->base, cfg->scale, cfg->dither, cfg->threads);
    jbi_vk_finish(s);
    if (s->failed) {
        r = jbi_vk_result(s->fail_result);
        release(s);
        *result = r;
        return NULL;
    }
    /* A scaled plane the device refused for a reason other than memory:
       unsupported, as a limit is above, rather than the fallback to 1x
       that jb_create reports as out of memory. */
    if (s->base.refused == JBI_CREATE_UNSUPPORTED) {
        release(s);
        *result = JBI_VK_UNSUPPORTED;
        return NULL;
    }
    /* Tests: the submission to drop, counted from here. */
    if (opt != NULL && opt->drop_submission > 0)
        s->drop_at = s->submits + (uint64_t)opt->drop_submission;
    *result = JBI_VK_OK;
    return &s->base;
}

/* The factory (config.h): jbi_vk_create with its reasons as the context's.
   No fallback to another backend. */
jbi_backend *jbi_vk_factory(const jbi_config *cfg, void *user, int *scale,
                            jbi_create_status *status)
{
    const jbi_vk_options *opt = user;
    int result;
    jbi_backend *b = jbi_vk_create(cfg, opt, scale, &result);

    *status = b != NULL                    ? JBI_CREATE_OK
              : result == JBI_VK_NO_MEMORY ? JBI_CREATE_NO_MEMORY
                                           : JBI_CREATE_UNSUPPORTED;
    return b;
}

/* ------------------------------------------------------------------------ */
/* Tests (vk.h) */

jbi_vk *jbi_vk_from(jbi_backend *b)
{
    return b != NULL && b->destroy == vk_destroy ? (jbi_vk *)b : NULL;
}

long jbi_vk_unsupported_draws(const jbi_vk *v)
{
    return v->unsupported;
}

int jbi_vk_failed(const jbi_vk *v)
{
    return v->failed;
}

int jbi_vk_failure(const jbi_vk *v)
{
    return v->failed ? (int)v->fail_result : 0;
}

const char *jbi_vk_device_name(const jbi_vk *v)
{
    return v->dev.props.deviceName;
}

uint64_t jbi_vk_readback_bytes(const jbi_vk *v)
{
    return v->readback.size;
}

int jbi_vk_fault_calls(const jbi_vk *v, int i)
{
#ifdef JBI_VK_FAULT_HOOK
    return i >= 0 && i < v->dev.nfaults ? v->dev.fault_calls[i] : -1;
#else
    (void)v;
    (void)i;
    return -1;
#endif
}

void jbi_vk_stats_get(jbi_vk *v, jbi_vk_stats *st)
{
    uint64_t done = 0;

    st->submits = v->submits;
    st->staged = v->staged;
    st->dispatches = v->dispatches;
    st->copies = v->copies;
    st->serial_dispatches = v->serial_dispatches;
    st->persp_dispatches = v->persp_dispatches;
    st->snapshots = v->snapshots;
    st->snapshot_dispatches = v->snapshot_dispatches;
    st->readbacks = v->readbacks;
    st->frames_taken = v->frames_taken;
    st->sync_checks = v->sync_checks;
    st->sync_faults = v->sync_faults;
    st->sync_marks_live = v->sync_marks_live;
    st->work_budget = v->batch_work;
    st->work_peak = v->work_peak;
    if (!v->failed &&
        v->dev.vk.GetSemaphoreCounterValue(v->dev.device, v->timeline, &done) != VK_SUCCESS)
        done = 0;
    st->completed = done;
}

/* The objects of one jbi_vk_run_compute. */
typedef struct {
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout layout;
    VkShaderModule module;
    VkPipeline pipe;
    VkDescriptorPool descriptors;
    VkDescriptorSet set;
    VkCommandPool pool;
    VkCommandBuffer cmd;
    jbi_vk_buffer buf;
} compute_run;

static VkResult compute_setup(jbi_vk *s, compute_run *c, const uint32_t *spirv, size_t bytes,
                              size_t size)
{
    const jbi_vk_fns *vk = &s->dev.vk;
    VkDevice dev = s->dev.device;
    VkDescriptorSetLayoutBinding binding;
    VkDescriptorSetLayoutCreateInfo sl;
    VkPushConstantRange push;
    VkPipelineLayoutCreateInfo pl;
    VkShaderModuleCreateInfo sm;
    VkComputePipelineCreateInfo cp;
    VkDescriptorPoolSize ps;
    VkDescriptorPoolCreateInfo dp;
    VkDescriptorSetAllocateInfo ds;
    VkDescriptorBufferInfo bi;
    VkWriteDescriptorSet w;
    VkCommandPoolCreateInfo cpool;
    VkCommandBufferAllocateInfo cb;
    VkResult r;

    if (jbi_vk_buffer_create(&s->dev, &c->buf, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                             VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                             VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != JBI_VK_OK)
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    memset(&binding, 0, sizeof binding);
    binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    memset(&sl, 0, sizeof sl);
    sl.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    sl.bindingCount = 1;
    sl.pBindings = &binding;
    if ((r = vk->CreateDescriptorSetLayout(dev, &sl, NULL, &c->set_layout)) != VK_SUCCESS)
        return c->set_layout = VK_NULL_HANDLE, r;
    memset(&push, 0, sizeof push);
    push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    push.size = 128;
    memset(&pl, 0, sizeof pl);
    pl.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &c->set_layout;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &push;
    if ((r = vk->CreatePipelineLayout(dev, &pl, NULL, &c->layout)) != VK_SUCCESS)
        return c->layout = VK_NULL_HANDLE, r;
    memset(&sm, 0, sizeof sm);
    sm.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    sm.codeSize = bytes;
    sm.pCode = spirv;
    if ((r = vk->CreateShaderModule(dev, &sm, NULL, &c->module)) != VK_SUCCESS)
        return c->module = VK_NULL_HANDLE, r;
    memset(&cp, 0, sizeof cp);
    cp.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cp.stage.module = c->module;
    cp.stage.pName = "main";
    cp.layout = c->layout;
    if ((r = vk->CreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cp, NULL, &c->pipe)) !=
        VK_SUCCESS)
        return c->pipe = VK_NULL_HANDLE, r;
    ps.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    ps.descriptorCount = 1;
    memset(&dp, 0, sizeof dp);
    dp.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dp.maxSets = 1;
    dp.poolSizeCount = 1;
    dp.pPoolSizes = &ps;
    if ((r = vk->CreateDescriptorPool(dev, &dp, NULL, &c->descriptors)) != VK_SUCCESS)
        return c->descriptors = VK_NULL_HANDLE, r;
    memset(&ds, 0, sizeof ds);
    ds.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ds.descriptorPool = c->descriptors;
    ds.descriptorSetCount = 1;
    ds.pSetLayouts = &c->set_layout;
    if ((r = vk->AllocateDescriptorSets(dev, &ds, &c->set)) != VK_SUCCESS)
        return r;
    bi.buffer = c->buf.buf;
    bi.offset = 0;
    bi.range = VK_WHOLE_SIZE;
    memset(&w, 0, sizeof w);
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet = c->set;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    w.pBufferInfo = &bi;
    vk->UpdateDescriptorSets(dev, 1, &w, 0, NULL);
    memset(&cpool, 0, sizeof cpool);
    cpool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpool.queueFamilyIndex = s->dev.family;
    if ((r = vk->CreateCommandPool(dev, &cpool, NULL, &c->pool)) != VK_SUCCESS)
        return c->pool = VK_NULL_HANDLE, r;
    memset(&cb, 0, sizeof cb);
    cb.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cb.commandPool = c->pool;
    cb.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cb.commandBufferCount = 1;
    return vk->AllocateCommandBuffers(dev, &cb, &c->cmd);
}

int jbi_vk_run_compute(jbi_vk *s, const uint32_t *spirv, size_t bytes, void *data, size_t size,
                       const void *push, uint32_t push_size, uint32_t groups)
{
    const jbi_vk_fns *vk = &s->dev.vk;
    VkDevice dev = s->dev.device;
    compute_run c;
    VkCommandBufferBeginInfo begin;
    VkMemoryBarrier host;
    VkTimelineSemaphoreSubmitInfo tl;
    VkSubmitInfo submit;
    VkSemaphoreWaitInfo wait;
    uint64_t value;
    VkResult r;

    jbi_vk_finish(s);
    if (s->failed || push_size > 128)
        return 0;
    memset(&c, 0, sizeof c);
    r = compute_setup(s, &c, spirv, bytes, size);
    if (r == VK_SUCCESS) {
        memcpy(c.buf.map, data, size);
        r = jbi_vk_buffer_flush(&s->dev, &c.buf, 0, size);
    }
    if (r == VK_SUCCESS) {
        memset(&begin, 0, sizeof begin);
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        r = vk->BeginCommandBuffer(c.cmd, &begin);
    }
    if (r == VK_SUCCESS) {
        vk->CmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c.pipe);
        vk->CmdBindDescriptorSets(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c.layout, 0, 1, &c.set,
                                  0, NULL);
        if (push_size > 0)
            vk->CmdPushConstants(c.cmd, c.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, push_size, push);
        vk->CmdDispatch(c.cmd, groups, 1, 1);
        memset(&host, 0, sizeof host);
        host.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        host.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vk->CmdPipelineBarrier(c.cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, NULL, 0, NULL);
        r = vk->EndCommandBuffer(c.cmd);
    }
    if (r == VK_SUCCESS) {
        value = s->submitted + 1;
        memset(&tl, 0, sizeof tl);
        tl.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
        tl.signalSemaphoreValueCount = 1;
        tl.pSignalSemaphoreValues = &value;
        memset(&submit, 0, sizeof submit);
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.pNext = &tl;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &c.cmd;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &s->timeline;
        jbi_vk_shared_lock(s->shared);
        r = vk->QueueSubmit(s->dev.queue, 1, &submit, VK_NULL_HANDLE);
        jbi_vk_shared_unlock(s->shared);
        if (r == VK_SUCCESS) {
            s->submitted = value;
            ++s->submits;
            ++s->dispatches;
            memset(&wait, 0, sizeof wait);
            wait.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
            wait.semaphoreCount = 1;
            wait.pSemaphores = &s->timeline;
            wait.pValues = &value;
            r = vk->WaitSemaphores(dev, &wait, UINT64_MAX);
            if (r == VK_SUCCESS && value > s->waited)
                s->waited = value;
        }
    }
    if (r == VK_SUCCESS)
        r = jbi_vk_buffer_invalidate(&s->dev, &c.buf, 0, size);
    if (r == VK_SUCCESS)
        memcpy(data, c.buf.map, size);
    else
        jbi_vk_log(&s->dev, "jitterbug: the test compute shader failed (%d)", (int)r);
    if (s->shared == NULL && !jbi_vk_device_idle(&s->dev)) {
        /* Its objects may still be in use: left, and the backend stops
           (its teardown then abandons the device, "Teardown"). */
        jbi_vk_fail(s, "vkDeviceWaitIdle", VK_ERROR_UNKNOWN);
        return 0;
    }
    vk->DestroyCommandPool(dev, c.pool, NULL);
    vk->DestroyDescriptorPool(dev, c.descriptors, NULL);
    vk->DestroyPipeline(dev, c.pipe, NULL);
    vk->DestroyShaderModule(dev, c.module, NULL);
    vk->DestroyPipelineLayout(dev, c.layout, NULL);
    vk->DestroyDescriptorSetLayout(dev, c.set_layout, NULL);
    jbi_vk_buffer_destroy(&s->dev, &c.buf);
    return r == VK_SUCCESS;
}
