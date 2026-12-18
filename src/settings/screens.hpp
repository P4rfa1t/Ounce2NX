// The tabs of the settings app and the activity that holds them.
#pragma once

#include <borealis.hpp>

namespace o2n::ui
{
brls::View* makeGameTab(int index);
brls::View* makeConsoleTab();
brls::View* makeAboutTab();
brls::View* makeNoGamesTab();

// The app's one screen: a header, the tabs on the left and the footer.
brls::Activity* mainActivity();
// Reads the games again and makes the tabs anew (after a removal), with
// the focus on tab `focus` (or the last game's).
void reloadTabs(int focus);

// A game tab's Remove card: Remove files and Uninstall game (remove_page.cpp);
// *filesButton: its Remove files button.
brls::View* removeCard(int index, brls::View** filesButton);
// Where the game tab on screen is scrolled to (0 without one), and back
// there with the focus on Remove files once the tabs are built anew.
float shownGameOffset();
void backToRemoveFiles(int index, float y);
}
