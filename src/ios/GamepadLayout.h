#pragma once

// Canonical touch gamepad geometry shared by Gamepad.m and host layout tests.
// Button slot indices match kPadButtons in Gamepad.m:
//  0:UP 1:DOWN 2:LEFT 3:RIGHT  4:A 5:B 6:X 7:Y
//  8:LB 9:RB 10:LT 11:RT  12:BACK 13:START  14:L3 15:R3
typedef struct {
    double x, y, w, h;
} PSPadRect;

typedef struct {
    PSPadRect btn[16];
    PSPadRect leftStick;
    PSPadRect rightStick;
} PSPadLayout;

static inline PSPadRect psPadRect(double x, double y, double w, double h) {
    return (PSPadRect){x, y, w, h};
}

static inline void psPadPlaceCross(PSPadRect *top, PSPadRect *bot,
                                   PSPadRect *left, PSPadRect *right,
                                   double cx, double cy, double step, double sz) {
    double h = sz * 0.5;
    *top   = psPadRect(cx - h, cy - step - h, sz, sz);
    *bot   = psPadRect(cx - h, cy + step - h, sz, sz);
    *left  = psPadRect(cx - step - h, cy - h, sz, sz);
    *right = psPadRect(cx + step - h, cy - h, sz, sz);
}

static inline PSPadLayout PSPadMeasure(double w, double h,
                                       double safeL, double safeT, double safeR, double safeB) {
    PSPadLayout out = {0};
    if (w < 240.0 || h < 200.0) return out;

    double pad = 12.0;
    double left = safeL + pad;
    double right = w - safeR - pad;
    double usableW = right - left;
    double bottom = h - safeB - 10.0;
    double gap = 6.0;

    if (h >= w) {
        // Portrait layout: game 16:9 viewport sits above; controller occupies the lower area.
        double stick = w < 380.0 ? 112.0 : 126.0;
        double fs = w < 380.0 ? 44.0 : 48.0;
        double ds = w < 380.0 ? 38.0 : 42.0;
        double shH = 36.0;
        double rowGap = 14.0;

        double row2H = stick > (3.0 * ds + 2.0 * gap) ? stick : (3.0 * ds + 2.0 * gap);
        double row1H = (3.0 * fs + 2.0 * gap) > stick ? (3.0 * fs + 2.0 * gap) : stick;

        double row2Top = bottom - row2H;
        double row1Top = row2Top - rowGap - row1H;
        double row0Top = row1Top - rowGap - shH;
        double minTop = safeT + 54.0 + (w * 9.0 / 16.0) + 6.0;
        if (row0Top < minTop) {
            double shift = minTop - row0Top;
            row0Top += shift;
            row1Top += shift * 0.5;
        }

        double shW = w < 380.0 ? 50.0 : 56.0;
        double midW = w < 380.0 ? 58.0 : 64.0;
        out.btn[8]  = psPadRect(left, row0Top, shW, shH);                                  // LB
        out.btn[10] = psPadRect(left + shW + gap, row0Top, shW, shH);                      // LT
        out.btn[12] = psPadRect(w * 0.5 - midW - 4.0, row0Top, midW, shH);                 // BACK
        out.btn[13] = psPadRect(w * 0.5 + 4.0, row0Top, midW, shH);                        // START
        out.btn[11] = psPadRect(right - 2.0 * shW - gap, row0Top, shW, shH);               // RT
        out.btn[9]  = psPadRect(right - shW, row0Top, shW, shH);                           // RB

        double lStickY = row1Top + (row1H - stick) * 0.5;
        out.leftStick = psPadRect(left + 4.0, lStickY, stick, stick);

        double step = fs * 0.90;
        double fcx = right - step - fs * 0.5 - 4.0;
        double fcy = row1Top + row1H * 0.5;
        psPadPlaceCross(&out.btn[7], &out.btn[4], &out.btn[6], &out.btn[5], fcx, fcy, step, fs);

        double dstep = ds * 1.02;
        double dcx = left + dstep + ds * 0.5 + 2.0;
        double dcy = row2Top + row2H * 0.5;
        psPadPlaceCross(&out.btn[0], &out.btn[1], &out.btn[2], &out.btn[3], dcx, dcy, dstep, ds);

        double rStickY = row2Top + (row2H - stick) * 0.5;
        out.rightStick = psPadRect(right - stick - 4.0, rStickY, stick, stick);

        double lr = 38.0;
        double midX = (dcx + dstep + ds * 0.5 + right - stick - 4.0) * 0.5;
        double midY = row2Top + row2H * 0.5;
        out.btn[14] = psPadRect(midX - lr * 0.5, midY - lr - 5.0, lr, lr);                 // L3
        out.btn[15] = psPadRect(midX - lr * 0.5, midY + 5.0, lr, lr);                      // R3
    } else {
        // Landscape layout:
        //  Top flanks (with extra top room): LT stacked above LB (left), RT stacked above RB (right)
        //  Lower corners: Large (~128pt) Left Stick and Right Stick
        //  Mid-lower reach: D-Pad lowered above/inward of Left Stick; ABXY lowered above/inward of Right Stick
        //  Bottom center: L3, BACK, START, R3 pill row
        double sH = h / 400.0;
        if (sH < 0.78) sH = 0.78;
        if (sH > 1.12) sH = 1.12;
        double sW = usableW / 720.0;
        if (sW < 0.74) sW = 0.74;
        if (sW > 1.12) sW = 1.12;
        double sc = sH < sW ? sH : sW;

        // 1. Stacked shoulders & triggers with extra breathing room at the top.
        double shW = 70.0 * sc;
        double shH = 33.0 * sc;
        double shGap = 11.0 * sc;
        double shY = safeT + 26.0 * sc;

        out.btn[10] = psPadRect(left, shY, shW, shH);                         // LT (top-left)
        out.btn[8]  = psPadRect(left, shY + shH + shGap, shW, shH);           // LB (below LT)
        out.btn[11] = psPadRect(right - shW, shY, shW, shH);                  // RT (top-right)
        out.btn[9]  = psPadRect(right - shW, shY + shH + shGap, shW, shH);    // RB (below RT)

        // 2. Large analog sticks in the original lower-left and lower-right corners.
        double stick = 128.0 * sc;
        double lStickX = left + 4.0;
        double lStickY = bottom - stick - 6.0;
        double rStickX = right - stick - 6.0;
        double rStickY = bottom - stick - 6.0;
        out.leftStick  = psPadRect(lStickX, lStickY, stick, stick);
        out.rightStick = psPadRect(rStickX, rStickY, stick, stick);

        // 3. D-Pad & ABXY lowered into comfortable thumb reach (diagonally nestled
        //    above-inward of the big circular sticks, clear of both shoulders & sticks).
        double ds = 35.0 * sc;
        double dstep = ds * 1.06;
        double dSpan = 2.0 * dstep + ds;
        double fs = 42.0 * sc;
        double fstep = fs * 1.02;
        double fSpan = 2.0 * fstep + fs;

        // Place D-Pad DOWN so its LEFT arm sits cleanly above the stick top, while
        // its DOWN arm sits cleanly to the right of the stick's right edge.
        double dcx = lStickX + stick + 14.0 * sc + ds * 0.5;
        double dcy = lStickY - 12.0 * sc - ds * 0.5;
        double minDcy = shY + 2.0 * shH + shGap + 10.0 * sc + dSpan * 0.5;
        if (dcy < minDcy && dcx - dSpan * 0.5 < left + shW + 8.0) dcy = minDcy;
        psPadPlaceCross(&out.btn[0], &out.btn[1], &out.btn[2], &out.btn[3], dcx, dcy, dstep, ds);

        // Mirror for ABXY: RIGHT arm (B) clears stick top, bottom arm (A) clears stick left edge.
        double fcx = rStickX - 14.0 * sc - fs * 0.5;
        double fcy = rStickY - 12.0 * sc - fs * 0.5;
        double minFcy = shY + 2.0 * shH + shGap + 10.0 * sc + fSpan * 0.5;
        if (fcy < minFcy && fcx + fSpan * 0.5 > right - shW - 8.0) fcy = minFcy;
        psPadPlaceCross(&out.btn[7], &out.btn[4], &out.btn[6], &out.btn[5], fcx, fcy, fstep, fs);

        // 4. L3 & R3 circles tucked down-and-outer above the Left & Right Sticks.
        double lrSz = 42.0 * sc;
        double shBot = shY + 2.0 * shH + shGap;
        double lrY = lStickY - lrSz - 16.0 * sc;
        if (lrY < shBot + 8.0 * sc) lrY = shBot + 8.0 * sc;

        double l3X = safeL + 4.0;
        double dLeftEdge = dcx - dstep - ds * 0.5;
        if (l3X + lrSz > dLeftEdge - 8.0 * sc) l3X = dLeftEdge - 8.0 * sc - lrSz;
        if (l3X < safeL) l3X = safeL;
        out.btn[14] = psPadRect(l3X, lrY, lrSz, lrSz);

        double r3X = w - safeR - 4.0 - lrSz;
        double fRightEdge = fcx + fstep + fs * 0.5;
        if (r3X < fRightEdge + 8.0 * sc) r3X = fRightEdge + 8.0 * sc;
        if (r3X + lrSz > w - safeR) r3X = w - safeR - lrSz;
        out.btn[15] = psPadRect(r3X, lrY, lrSz, lrSz);

        // 5. BACK tucked beside the bottom-right of Left Stick; START beside the bottom-left of Right Stick.
        double midW = 54.0 * sc;
        double midH = 30.0 * sc;
        double midY = bottom - midH - 6.0 * sc;
        double backX = lStickX + stick + 10.0 * sc;
        double startX = rStickX - 10.0 * sc - midW;
        if (backX + midW + 8.0 > startX) {
            double c = (backX + startX + midW) * 0.5;
            backX = c - midW - 4.0;
            startX = c + 4.0;
        }
        out.btn[12] = psPadRect(backX, midY, midW, midH);                                  // BACK
        out.btn[13] = psPadRect(startX, midY, midW, midH);                                 // START
    }
    return out;
}
