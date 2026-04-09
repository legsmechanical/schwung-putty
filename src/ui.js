/* Putty — minimal standalone UI */

globalThis.init = function () {
    clear_screen();
    print(2, 2, 'Putty', 1);
    print(2, 14, 'Use Signal Chain', 1);
    print(2, 24, 'Shadow UI to edit', 1);
    print(2, 34, 'parameters.', 1);
};

globalThis.tick = function () {};
globalThis.onMidiMessageInternal = function () {};
globalThis.onMidiMessageExternal = function () {};
