#include "GuiStallDump.h"

#include <QJSEngine>
#include <QMetaObject>

#include "GuiStallTracer.h"

namespace stalltrace {

void watchEngine(QJSEngine *engine)
{
    if (!engine || !dumpEnabled())
        return;
    // setInterrupted only stores a flag the interpreter polls, so it is safe from another thread.
    // While the flag is set every JS evaluation aborts, so bindings evaluated after the interrupted call
    // returns lose their values. The GUI thread clears it itself at its first turn of the event loop
    // instead of waiting for the watchdog's next poll.
    addInterruptHook(engine, [engine](bool on) {
        engine->setInterrupted(on);
        if (on && releaseOnGuiTurn()) {
            QMetaObject::invokeMethod(
                engine, [engine] { engine->setInterrupted(false); }, Qt::QueuedConnection);
        }
    });
}

void unwatchEngine(QJSEngine *engine)
{
    removeInterruptHook(engine);
}

}
