// Deck page (page 2): three app-style icons (Claude / Instagram / Spotify), logos drawn from
// primitives. Taps queue a PC action via netDeckEvent (toast: Opening X... / Start pc_mic.py). Arduino only.
#pragma once
#include "pager.h"

class DeckPage : public Page {
 public:
  DeckPage();
  void update(float dt) override;
  void render(const Strip &s) override;
  void onTouchDown(int x, int y) override;
  void onTouchMove(int x, int y) override;
  void onTap(int x, int y) override;
  void onTouchUp() override;
  void onHide() override;

 private:
  int pressed_;     // card shown pressed (-1 none)
  int downId_;      // card under the finger at touch-down
  bool armed_;
  float hl_[3];
  float toast_;     // seconds left
  int toastSlot_;
  int hitTest(int x, int y) const;
};
