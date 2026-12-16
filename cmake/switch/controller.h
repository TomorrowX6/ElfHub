#ifndef ELFHUB_SWITCH_CONTROLLER_H
#define ELFHUB_SWITCH_CONTROLLER_H

#include <SDL.h>
#ifdef __SWITCH__
#include <switch.h>
#endif

static inline SDL_GameControllerButton elfhub_switch_face_button(
    SDL_GameController *controller,
    SDL_JoystickID joystick,
    SDL_GameControllerButton button)
{
#ifdef __SWITCH__
    (void)joystick;
    if (button != SDL_CONTROLLER_BUTTON_A && button != SDL_CONTROLLER_BUTTON_B)
        return button;

    /* Map SDL player index to libnx HidNpadIdType (never cast SDL_JoystickInstanceID). */
    HidNpadIdType id = HidNpadIdType_No1;
    int player = controller ? SDL_GameControllerGetPlayerIndex(controller) : -1;
    if (player >= 0 && player <= 7) {
        if (player == 0 &&
            (hidGetNpadStyleSet(HidNpadIdType_Handheld) & HidNpadStyleTag_NpadHandheld)) {
            id = HidNpadIdType_Handheld;
        } else {
            id = (HidNpadIdType)(HidNpadIdType_No1 + player);
        }
    } else if (hidGetNpadStyleSet(HidNpadIdType_Handheld) & HidNpadStyleTag_NpadHandheld) {
        id = HidNpadIdType_Handheld;
    }

    /* Match devkitPro SDL's sideways Joy-Con mapping for single Joy-Con slots. */
    if (id != HidNpadIdType_Handheld &&
        !(hidGetNpadStyleSet(id) & HidNpadStyleTag_NpadJoyDual) &&
        (hidGetNpadDeviceType(id) & (HidDeviceTypeBits_JoyLeft | HidDeviceTypeBits_JoyRight)))
        return button;

    /* devkitPro exposes physical Nintendo A as raw button 0. Standard SDL Xbox layout
     * swaps A/B unless a native Nintendo mapping binds A->0, B->1. */
    if (controller) {
        SDL_GameControllerButtonBind a = SDL_GameControllerGetBindForButton(controller, SDL_CONTROLLER_BUTTON_A);
        SDL_GameControllerButtonBind b = SDL_GameControllerGetBindForButton(controller, SDL_CONTROLLER_BUTTON_B);
        if (a.bindType == SDL_CONTROLLER_BINDTYPE_BUTTON && a.value.button == 0 &&
            b.bindType == SDL_CONTROLLER_BINDTYPE_BUTTON && b.value.button == 1)
            return button;
    }
    return button == SDL_CONTROLLER_BUTTON_A ? SDL_CONTROLLER_BUTTON_B : SDL_CONTROLLER_BUTTON_A;
#else
    (void)controller;
    (void)joystick;
    return button;
#endif
}

#endif /* ELFHUB_SWITCH_CONTROLLER_H */
