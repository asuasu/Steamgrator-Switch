#pragma once

struct Shared;
struct sc_session;
class KeepAlive;

void ach_worker_step(Shared& sh, sc_session& s);

// During a download only the first thread works. False when there was nothing to do.
bool ach_cover_step(Shared& sh, KeepAlive& assets, KeepAlive& cdn, bool first);
