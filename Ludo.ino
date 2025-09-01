/*
  Ludo – ESP32 – 101 NeoPixels – 2 Buttons – Full Rules + Six-Cap Extras
  Buttons are ACTIVE-HIGH with INPUT_PULLDOWN.

  LED order (single chain):
    0..51   main ring (start at Red start, clockwise)
    52..57  RED home
    58..63  GREEN home
    64..69  BLUE home
    70..75  YELLOW home
    76..79  RED yard (4)
    80..83  GREEN yard (4)
    84..87  BLUE yard (4)
    88..91  YELLOW yard (4)
    92..100 dice 3x3 (snake wiring supported via diceMap[])

  Buttons:
    SELECT (GPIO 27): cycle (startup = player count; turn = token)
    ROLL   (GPIO 26): confirm (startup) / roll dice / confirm move
    -> ACTIVE-HIGH: released=LOW, pressed=HIGH. Internal pulldowns enabled.

  Extra turns:
    - Rolling 6: +1 extra, capped at max 3 consecutive six-derived extras
    - Capture: +1 extra (beyond six cap)
    - Finish:  +1 extra (beyond six cap)

  Safe stars: 0,8,13,21,26,34,39,47 (no capture there)
*/

#include <Adafruit_NeoPixel.h>

// ---------- CONFIG ----------
#define DATA_PIN       5
#define LED_BRIGHTNESS 40

// Buttons (now ACTIVE-HIGH)
#define ROLL_BTN_PIN    26
#define SELECT_BTN_PIN  27

#define TOTAL_LEDS      101
#define MAIN_COUNT      52
#define HOME_LEN        6
#define DICE_START      92
#define DICE_LEDS       9

Adafruit_NeoPixel strip(TOTAL_LEDS, DATA_PIN, NEO_GRB + NEO_KHZ800);

// ---------- MAPPING ----------
uint16_t MAIN_LED[MAIN_COUNT] = {
  0,1,2,3,4,5,6,7,8,9,10,11,12,
  13,14,15,16,17,18,19,20,21,22,23,24,25,
  26,27,28,29,30,31,32,33,34,35,36,37,38,
  39,40,41,42,43,44,45,46,47,48,49,50,51
};
uint16_t HOME_LED[4][HOME_LEN] = {
  { 52,53,54,55,56,57 }, // RED
  { 58,59,60,61,62,63 }, // GREEN
  { 64,65,66,67,68,69 }, // BLUE
  { 70,71,72,73,74,75 }  // YELLOW
};
uint16_t YARD_LED[4][4] = {
  { 76,77,78,79 }, { 80,81,82,83 }, { 84,85,86,87 }, { 88,89,90,91 }
};
const uint8_t START_INDEX[4] = { 0, 13, 26, 39 };
const uint8_t HOME_ENTRY [4] = { 50, 11, 24, 37 };
const uint8_t SAFE_MAIN[]   = { 0, 8, 13, 21, 26, 34, 39, 47 };
const uint8_t SAFE_COUNT    = sizeof(SAFE_MAIN);

// Dice (3×3). If straight rows, use {0,1,2,3,4,5,6,7,8}.
uint8_t diceMap[DICE_LEDS] = {0,1,2,5,4,3,6,7,8};
const uint8_t faces[6][7] = {
  {1,4,255,255,255,255,255},
  {0,8,255,255,255,255,255},
  {0,4,8,255,255,255,255},
  {0,2,6,8,255,255,255},
  {0,2,4,6,8,255},
  {0,2,3,5,6,8,255}
};

// ---------- 3×3 GLYPHS ----------
const uint8_t GLYPH_2[] = {0,1,2,5,4,3,6,7,8,255};
const uint8_t GLYPH_3[] = {0,1,2,5,8,7,6,4,255};
const uint8_t GLYPH_4[] = {0,2,3,4,5,8,255};
const uint8_t GLYPH_R[] = {0,1,2,3,4,5,6,8,255};

// ---------- GAME STATE ----------
enum Player : uint8_t { RED=0, GREEN=1, BLUE=2, YELLOW=3, PCOUNT=4 };
enum TState  : uint8_t { IN_YARD=0, ON_MAIN=1, IN_HOME=2, FINISHED=3 };

struct Token { TState state; int16_t mainIdx; int8_t homeStep; };
struct PlayerState { Player id; Token tok[4]; };

PlayerState P[PCOUNT];
bool active[PCOUNT] = {true,true,true,true};
uint8_t activeCount = 4;
Player currentPlayer = RED;

uint32_t PCOLOR[4], COLOR_BG_DIM, COLOR_SAFE, COLOR_WHITE;
uint8_t  lastRoll = 1;
uint8_t  sixStreak = 0;   // counts consecutive rolls of 6 (for six-based extra cap)

// Two-button UI
enum Phase : uint8_t { STARTUP=0, WAIT_ROLL=1, SELECTING=2, ANIMATING=3 };
Phase phase = STARTUP;

struct Move {
  bool ok=false, capture=false, finish=false;
  TState fromState=IN_YARD;
  int8_t tokenIdx=-1;
  int16_t mainIdx=-1;
  int8_t  homeStep=-1;
};
struct Choice { Move mv; };
Choice choices[8]; uint8_t choiceCount=0;
uint8_t selIndex=0;

unsigned long lastBlink=0; bool blinkOn=false;

// ---------- ROBUST BUTTON DEBOUNCE (active-HIGH, pulldown) ----------
struct Button {
  uint8_t pin;
  bool lastState;
  unsigned long lastTime;
};
Button rollBtn   = {ROLL_BTN_PIN, false, 0};
Button selectBtn = {SELECT_BTN_PIN, false, 0};
const unsigned long DEBOUNCE_MS = 200;   // adjust feel (200ms = very safe)

bool checkButton(Button &b) {
  bool reading = (digitalRead(b.pin) == HIGH);   // HIGH = pressed
  unsigned long now = millis();
  if (reading != b.lastState && (now - b.lastTime) > DEBOUNCE_MS) {
    b.lastTime = now;
    b.lastState = reading;
    if (reading) return true;  // trigger only on press edge
  }
  return false;
}

// ---------- HELPERS ----------
bool safeSquare(uint8_t idx){ for(uint8_t i=0;i<SAFE_COUNT;i++) if(SAFE_MAIN[i]==idx) return true; return false; }
uint8_t countPlayerOnMain(Player p, uint8_t idx){ uint8_t c=0; for(uint8_t t=0;t<4;t++) if(P[p].tok[t].state==ON_MAIN && P[p].tok[t].mainIdx==idx) c++; return c; }
bool opponentBlockAt(uint8_t idx, Player self){
  for(uint8_t p=0;p<PCOUNT;p++) if(p!=self && active[p]) if(countPlayerOnMain((Player)p, idx)>=2) return true;
  return false;
}
bool canTraverse(Player self, uint8_t from, uint8_t steps){
  for(uint8_t s=1;s<=steps;s++){ uint8_t idx=(from+s)%MAIN_COUNT; if(opponentBlockAt(idx,self)) return false; }
  return true;
}
bool ownAt(Player self, uint8_t idx){ return countPlayerOnMain(self, idx)>0; }
bool oppAt(Player self, uint8_t idx){
  for(uint8_t p=0;p<PCOUNT;p++) if(p!=self && active[p])
    for(uint8_t t=0;t<4;t++)
      if(P[p].tok[t].state==ON_MAIN && P[p].tok[t].mainIdx==idx) return true;
  return false;
}
void sendOppHomeAt(uint8_t idx, Player self){
  for(uint8_t p=0;p<PCOUNT;p++) if(p!=self && active[p])
    for(uint8_t t=0;t<4;t++)
      if(P[p].tok[t].state==ON_MAIN && P[p].tok[t].mainIdx==idx){
        P[p].tok[t].state=IN_YARD; P[p].tok[t].mainIdx=-1; P[p].tok[t].homeStep=-1;
      }
}
Player nextActive(Player p){
  for(uint8_t i=1;i<=PCOUNT;i++){ Player n=(Player)((p+i)%PCOUNT); if(active[n]) return n; }
  return p;
}

// ---------- RENDER ----------
void clearBoard(){ for(uint16_t i=0;i<TOTAL_LEDS;i++) strip.setPixelColor(i,0); }
void paintBg(){
  for(uint8_t i=0;i<MAIN_COUNT;i++) strip.setPixelColor(MAIN_LED[i], COLOR_BG_DIM);
  for(uint8_t i=0;i<SAFE_COUNT;i++) strip.setPixelColor(MAIN_LED[SAFE_MAIN[i]], COLOR_SAFE);
}
void drawYards(){
  for(uint8_t p=0;p<PCOUNT;p++){
    if(!active[p]){ for(uint8_t k=0;k<4;k++) strip.setPixelColor(YARD_LED[p][k],0); continue; }
    uint8_t inBase=0; for(uint8_t t=0;t<4;t++) if(P[p].tok[t].state==IN_YARD) inBase++;
    for(uint8_t k=0;k<4;k++) strip.setPixelColor(YARD_LED[p][k], 0);
    for(uint8_t k=0;k<inBase && k<4;k++) strip.setPixelColor(YARD_LED[p][k], PCOLOR[p]);
  }
}
void drawTokens(){
  paintBg();
  for(uint8_t p=0;p<PCOUNT;p++) if(active[p]){
    uint32_t c=PCOLOR[p];
    for(uint8_t t=0;t<4;t++) if(P[p].tok[t].state==ON_MAIN){
      uint8_t idx=P[p].tok[t].mainIdx;
      if(countPlayerOnMain((Player)p, idx)>=2) strip.setPixelColor(MAIN_LED[idx], COLOR_WHITE);
      else strip.setPixelColor(MAIN_LED[idx], c);
    }
    for(uint8_t t=0;t<4;t++) if(P[p].tok[t].state==IN_HOME){
      strip.setPixelColor(HOME_LED[p][P[p].tok[t].homeStep], c);
    }
  }
  drawYards();
  strip.show();
}

// Dice helpers
void clearDice(){ for(uint8_t i=0;i<DICE_LEDS;i++) strip.setPixelColor(DICE_START+i,0); }
void showGlyph(const uint8_t* glyph, uint32_t c){
  clearDice(); for(uint8_t i=0;i<9;i++){ uint8_t idx=glyph[i]; if(idx==255) break; strip.setPixelColor(DICE_START + diceMap[idx], c); } strip.show();
}
void showDicePips(uint8_t v, uint32_t c){
  clearDice(); const uint8_t* arr=faces[v-1];
  for(uint8_t k=0;k<7;k++){ uint8_t idx=arr[k]; if(idx==255) break; strip.setPixelColor(DICE_START + diceMap[idx], c); }
  strip.show();
}
uint8_t rollDice(){
  unsigned long start=millis(); uint8_t face=1;
  while(millis()-start<900){ face=random(1,7); showDicePips(face, COLOR_WHITE); delay(70+random(0,60)); }
  face=random(1,7);
  for(uint8_t i=0;i<2;i++){ showDicePips(face, COLOR_WHITE); delay(120); clearDice(); strip.show(); delay(80); }
  showDicePips(face, COLOR_WHITE);
  return face;
}

// ---------- RULES ----------
Move testMove(Player pl, int8_t t, uint8_t roll){
  Move m; m.tokenIdx=t; Token &tk=P[pl].tok[t]; m.fromState=tk.state;
  if(!active[pl]) return m;

  if(tk.state==IN_YARD){
    if(roll!=6) return m;
    uint8_t start=START_INDEX[pl];
    if(ownAt(pl,start)) return m;
    if(opponentBlockAt(start,pl)) return m;
    m.ok=true; m.mainIdx=start;
    return m;
  }
  if(tk.state==ON_MAIN){
    uint8_t pos=tk.mainIdx;
    if(!canTraverse(pl,pos,roll)) return m;
    uint8_t distToEntry=(HOME_ENTRY[pl]+MAIN_COUNT-pos)%MAIN_COUNT;
    if(roll<=distToEntry){
      uint8_t dest=(pos+roll)%MAIN_COUNT;
      if(opponentBlockAt(dest,pl)) return m;
      m.ok=true; m.mainIdx=dest;
      if(!safeSquare(dest) && oppAt(pl,dest)) m.capture=true;
      return m;
    } else {
      uint8_t stepsIntoHome = roll - distToEntry - 1;
      if(stepsIntoHome>=HOME_LEN) return m;
      m.ok=true; m.homeStep=stepsIntoHome;
      if(stepsIntoHome==HOME_LEN-1){ m.finish=true; }
      return m;
    }
  }
  if(tk.state==IN_HOME){
    int8_t dest=tk.homeStep+roll; if(dest>=HOME_LEN) return m;
    m.ok=true; m.homeStep=dest;
    if(dest==HOME_LEN-1){ m.finish=true; }
    return m;
  }
  return m;
}

void applyMove(Player pl, const Move& m){
  Token &tk=P[pl].tok[m.tokenIdx];
  if(tk.state==IN_YARD && m.ok){
    tk.state=ON_MAIN; tk.mainIdx=m.mainIdx; tk.homeStep=-1;
    return;
  }
  if(tk.state==ON_MAIN){
    if(m.homeStep<0){ tk.mainIdx=m.mainIdx; if(m.capture) sendOppHomeAt(m.mainIdx,pl); }
    else { tk.state=IN_HOME; tk.mainIdx=-1; tk.homeStep=m.homeStep; }
    return;
  }
  if(tk.state==IN_HOME){
    tk.homeStep=m.homeStep; if(m.finish) tk.state=FINISHED;
  }
}

bool allFinished(Player pl){ uint8_t fin=0; for(uint8_t t=0;t<4;t++) if(P[pl].tok[t].state==FINISHED) fin++; return fin==4; }

// ---------- CHOICES / SELECTION ----------
void buildChoices(Player pl, uint8_t roll){
  choiceCount=0;
  for(int8_t t=0;t<4;t++){ Move m=testMove(pl,t,roll); if(m.ok) choices[choiceCount++].mv=m; }
  selIndex=0; blinkOn=false; lastBlink=millis();
}

void renderSelectionBlink(){
  drawTokens();
  if(choiceCount==0) return;
  Move &m=choices[selIndex].mv;
  uint32_t base=PCOLOR[currentPlayer];
  uint16_t led=0;
  Token &tk=P[currentPlayer].tok[m.tokenIdx];
  if(tk.state==IN_YARD)            led = MAIN_LED[START_INDEX[currentPlayer]];
  else if(tk.state==ON_MAIN)       led = MAIN_LED[tk.mainIdx];
  else if(tk.state==IN_HOME)       led = HOME_LED[currentPlayer][tk.homeStep];
  strip.setPixelColor(led, blinkOn ? COLOR_WHITE : base);
  strip.show();
}

// ---------- FLOW ----------
void initPlayers(){
  for(uint8_t p=0;p<PCOUNT;p++){
    P[p].id=(Player)p;
    for(uint8_t t=0;t<4;t++){ P[p].tok[t].state=IN_YARD; P[p].tok[t].mainIdx=-1; P[p].tok[t].homeStep=-1; }
  }
}

void showRollReady(){ showGlyph(GLYPH_R, PCOLOR[currentPlayer]); }
void enterWaitRoll(){ phase = WAIT_ROLL; showRollReady(); }

void doRoll(){
  lastRoll = rollDice();
  // track six streak (for six-based extra cap)
  if(lastRoll==6) sixStreak++; else sixStreak=0;

  buildChoices(currentPlayer, lastRoll);
  if(choiceCount==0){
    bool sixExtraAllowed = (lastRoll==6 && sixStreak <= 3);
    if(!sixExtraAllowed){ currentPlayer = nextActive(currentPlayer); sixStreak=0; }
    enterWaitRoll();
    return;
  }
  phase = SELECTING;
}

void animatePath(const Token before, const Move& m, Player pl){
  if(before.state==IN_YARD){
    for(uint8_t i=0;i<2;i++){ strip.setPixelColor(MAIN_LED[m.mainIdx], COLOR_WHITE); strip.show(); delay(100); strip.setPixelColor(MAIN_LED[m.mainIdx], PCOLOR[pl]); strip.show(); delay(100); }
    return;
  }
  if(before.state==ON_MAIN){
    uint8_t from=before.mainIdx;
    uint8_t distToEntry=(HOME_ENTRY[pl]+MAIN_COUNT-from)%MAIN_COUNT;
    if(m.homeStep<0){
      for(uint8_t s=1;;s++){ uint8_t idx=(from+s)%MAIN_COUNT; strip.setPixelColor(MAIN_LED[idx], COLOR_WHITE); strip.show(); delay(40); if(idx==m.mainIdx) break; }
    } else {
      for(uint8_t s=1; s<=distToEntry+1; s++){ uint8_t idx=(from+s)%MAIN_COUNT; strip.setPixelColor(MAIN_LED[idx], COLOR_WHITE); strip.show(); delay(40); }
      for(uint8_t s=0; s<=m.homeStep; s++){ strip.setPixelColor(HOME_LED[pl][s], COLOR_WHITE); strip.show(); delay(50); }
    }
    return;
  }
  if(before.state==IN_HOME){
    for(uint8_t s=before.homeStep+1; s<=m.homeStep; s++){ strip.setPixelColor(HOME_LED[pl][s], COLOR_WHITE); strip.show(); delay(60); }
  }
}

void confirmSelectionAndMove(){
  Move mv = choices[selIndex].mv;
  Token before = P[currentPlayer].tok[mv.tokenIdx];

  phase = ANIMATING;
  animatePath(before, mv, currentPlayer);
  applyMove(currentPlayer, mv);
  drawTokens();

  // -------- Extra turn logic (six-cap + capture/finish extras) --------
  uint8_t extraTurns = 0;

  // Six-derived extra: only for first 3 consecutive sixes
  if(lastRoll == 6 && sixStreak <= 3) extraTurns += 1;

  // Capture extra(s) (beyond six cap)
  if(mv.capture) extraTurns += 1;  // if you later count multiple captures, add that count

  // Finish extra (beyond six cap)
  if(mv.finish)  extraTurns += 1;

  // Winner flash
  if(allFinished(currentPlayer)){
    for(uint8_t i=0;i<6;i++){ clearBoard(); strip.show(); delay(80); drawTokens(); strip.show(); delay(100); }
  }

  if(extraTurns > 0){
    // keep same player; do not reset sixStreak
    enterWaitRoll();
  } else {
    currentPlayer = nextActive(currentPlayer);
    sixStreak = 0;
    enterWaitRoll();
  }
}

// ---------- STARTUP (player count select) ----------
uint8_t desiredPlayers = 2;

void applyPlayerCount(uint8_t n){
  activeCount = n;
  for(uint8_t i=0;i<PCOUNT;i++) active[i] = (i < n); // Red.. up to n in order
  currentPlayer = RED;
  sixStreak = 0;
  initPlayers();
  drawTokens();
  showRollReady();
}

// ---------- SETUP / LOOP ----------
void setup(){
  // Buttons: active-HIGH with pulldowns
  pinMode(ROLL_BTN_PIN,   INPUT_PULLDOWN);
  pinMode(SELECT_BTN_PIN, INPUT_PULLDOWN);

  strip.begin(); strip.setBrightness(LED_BRIGHTNESS);
  strip.clear(); strip.show();
  randomSeed(analogRead(0));

  PCOLOR[RED]    = strip.Color(255, 30,  30);
  PCOLOR[GREEN]  = strip.Color( 30,255,  60);
  PCOLOR[BLUE]   = strip.Color( 50,120, 255);
  PCOLOR[YELLOW] = strip.Color(255,180,  30);
  COLOR_BG_DIM   = strip.Color(5,5,5);
  COLOR_SAFE     = strip.Color(10,20,10);
  COLOR_WHITE    = strip.Color(255,255,255);

  initPlayers();
  drawTokens();

  // Startup: choose 2/3/4 players with SELECT; confirm with ROLL
  phase = STARTUP;
  desiredPlayers = 2;
  showGlyph(GLYPH_2, COLOR_WHITE);
}

void loop(){
  // Blinking during selection phase
  if(phase==SELECTING){
    unsigned long now=millis();
    if(now - lastBlink > 300){ lastBlink=now; blinkOn=!blinkOn; renderSelectionBlink(); }
  }

  // Read buttons (edge-triggered, debounced)
  bool rollPressed   = checkButton(rollBtn);
  bool selectPressed = checkButton(selectBtn);

  if(phase==STARTUP){
    if(selectPressed){
      desiredPlayers = (desiredPlayers==4)?2:(desiredPlayers+1);
      if(desiredPlayers==2)      showGlyph(GLYPH_2, COLOR_WHITE);
      else if(desiredPlayers==3) showGlyph(GLYPH_3, COLOR_WHITE);
      else                       showGlyph(GLYPH_4, COLOR_WHITE);
    }
    if(rollPressed){
      applyPlayerCount(desiredPlayers);
      phase = WAIT_ROLL;
    }
    return;
  }

  if(phase==WAIT_ROLL){
    // keep showing 'R' in current player's color
    showRollReady();
    if(rollPressed) doRoll();
    return;
  }

  if(phase==SELECTING){
    if(selectPressed){
      if(choiceCount>0){ selIndex = (selIndex+1) % choiceCount; /* blink updates */ }
    }
    if(rollPressed){
      confirmSelectionAndMove();
    }
    return;
  }

  // ANIMATING handled inside confirmSelectionAndMove()
}
