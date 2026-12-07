#pragma once

class QJSEngine;

namespace stalltrace {

// Registers an engine for the stall dump (LIGHTNING_GUI_STALL_DUMP, see
// app/GuiStallTracer.h). GUI thread only; a no-op while the dump is off.
// Unwatch before the engine is destroyed.
void watchEngine(QJSEngine *engine);
void unwatchEngine(QJSEngine *engine);

}
