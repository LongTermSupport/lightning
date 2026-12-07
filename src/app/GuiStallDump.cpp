#include "GuiStallDump.h"

#include <QJSEngine>

#include "GuiStallTracer.h"

namespace stalltrace {

void watchEngine(QJSEngine *engine)
{
    if (!engine || !dumpEnabled())
        return;
    // setInterrupted only stores a flag the interpreter polls, so it is safe from another thread.
    addInterruptHook(engine, [engine](bool on) { engine->setInterrupted(on); });
}

void unwatchEngine(QJSEngine *engine)
{
    removeInterruptHook(engine);
}

}
