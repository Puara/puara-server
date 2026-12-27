// N-API binding around puara-gestures, so puara-server can drive the real C++
// descriptors instead of the JS ports in src/shared/gestures.js.
//
// One `Bank` per connected phone. The bridge hands it a frame of raw sensor and
// touch data at its tick and gets back every descriptor's outputs, which it then
// emits over OSC and publishes for the dashboard. The descriptors time
// themselves from the C++ monotonic clock, so a Bank must be fed in real time.
//
// A phone browser gives no raw magnetometer reading, which rules out Heading and
// ImuCalibration, and phones have no pressure sensor, which rules out Breath. The orientation
// that the browser fuses from the phone's sensors (the deviceorientation angles)
// drives Pointer, its dome and screen projections, and Sweep.
//
// Combo runs twice. `combo` reads the buttons and the stick of the phone's
// surface, which the bridge passes to input() as they arrive, because the tick
// is too slow for the 50 ms of a chord. `phrase` reads gestures of the other
// descriptors at the tick, with longer times, and the zone of the first finger,
// which is a group of states.
//
// "Add a descriptor" in docs/GESTURE-TESTER.md lists the places to edit.

#include <napi.h>
#include <puara/gestures.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace {

// Matches GRAVITY_ALPHA in src/clients/player.js: browsers expose
// `acceleration` (gravity-free) unreliably, so the gravity vector is low-passed
// out of `accelerationIncludingGravity` instead. Done here rather than on the
// phone so the addon takes exactly what the browser reported.
constexpr double kGravityAlpha = 0.03;

double numberAt(const Napi::Object& object, const char* key, double fallback)
{
  Napi::Value value = object.Get(key);
  return value.IsNumber() ? value.As<Napi::Number>().DoubleValue() : fallback;
}

// Overwrites `target` only when the key holds a number, so a partial params
// object leaves the rest of the tuning alone. A negative number for an
// unsigned member (a time in milliseconds) reads as 0.
template <typename T>
void readInto(const Napi::Object& object, const char* key, T& target)
{
  double value = numberAt(object, key, static_cast<double>(target));
  if constexpr(std::is_unsigned_v<T>)
    value = std::max(0.0, value);
  target = static_cast<T>(value);
}

// True when the key holds a number other than 0.
bool flagAt(const Napi::Object& object, const char* key, bool fallback)
{
  return numberAt(object, key, fallback ? 1.0 : 0.0) != 0.0;
}

// The numbers of a JS array, 0 for each one that is missing.
template <std::size_t N>
std::array<double, N> numbersIn(const Napi::Value& value)
{
  std::array<double, N> numbers{};
  if(!value.IsArray())
    return numbers;
  const Napi::Array array = value.As<Napi::Array>();
  for(uint32_t i = 0; i < N && i < array.Length(); i++)
  {
    const Napi::Value entry = array.Get(i);
    if(entry.IsNumber())
      numbers[i] = entry.As<Napi::Number>().DoubleValue();
  }
  return numbers;
}

puara_gestures::Coord2D pairIn(const Napi::Value& value)
{
  const auto [x, y] = numbersIn<2>(value);
  return {x, y};
}

puara_gestures::Coord3D vectorIn(const Napi::Value& value)
{
  const auto [x, y, z] = numbersIn<3>(value);
  return {x, y, z};
}

double magnitude(const puara_gestures::Coord3D& v)
{
  return std::hypot(v.x, v.y, v.z);
}

// What a phone sent since the last tick.
struct Frame
{
  puara_gestures::Coord3D accel; // m/s^2, gravity included
  puara_gestures::Coord3D gyro;  // deg/s, in the phone's order: about z, x and y
  puara_gestures::Coord3D orientation; // degrees: alpha, beta and gamma
  int touchCount = 0;
  puara_gestures::Coord2D primary;   // first finger
  puara_gestures::Coord2D secondary; // second finger

  bool touched() const { return touchCount > 0; }

  // deg/s about the axes x, y and z that the accelerometer uses
  puara_gestures::Coord3D rotationRate() const { return {gyro.y, gyro.z, gyro.x}; }
};

Frame readFrame(const Napi::Object& object)
{
  Frame frame;
  frame.accel = vectorIn(object.Get("accel"));
  frame.gyro = vectorIn(object.Get("gyro"));
  frame.orientation = vectorIn(object.Get("orientation"));

  const Napi::Value touches = object.Get("touches");
  if(touches.IsArray())
  {
    const Napi::Array fingers = touches.As<Napi::Array>();
    frame.touchCount = static_cast<int>(fingers.Length());
    frame.primary = pairIn(fingers.Get(0u));
    frame.secondary = pairIn(fingers.Get(1u));
  }
  return frame;
}

// Buttons that commands can name. A surface with buttons of these names plays
// them (the gamepad surface has them all).
constexpr std::array<const char*, 10> kComboButtons{
    "south", "east", "west", "north", "l1", "r1", "l2", "r2", "select", "start"};

// Zones that phrases can name, from zone0 to zone7. `zonesCount` chooses how many
// of them the screen has.
constexpr int kMaxZones = 8;

const char* describeError(int error)
{
  using puara_gestures::Combo;
  switch(error)
  {
    case Combo::EmptySequence:
      return "the sequence is empty";
    case Combo::SyntaxError:
      return "the sequence does not follow the notation";
    case Combo::UnknownSymbol:
      return "the sequence uses an unknown name";
    case Combo::HoldOnEvent:
      return "an input without duration cannot be held";
    case Combo::TooLong:
      return "the sequence is too long";
    case Combo::DuplicateName:
      return "another command has this name";
    case Combo::TooManyCommands:
      return "there are too many commands";
    default:
      return "unknown error";
  }
}

// A JS object under construction. Chainable so a descriptor's outputs read as
// its list of names and values.
class Fields
{
public:
  explicit Fields(Napi::Env env)
      : env_(env)
      , object_(Napi::Object::New(env))
  {
  }

  Fields& num(const char* key, double value)
  {
    object_.Set(key, Napi::Number::New(env_, value));
    return *this;
  }

  Fields& flag(const char* key, bool value)
  {
    object_.Set(key, Napi::Boolean::New(env_, value));
    return *this;
  }

  Fields& text(const char* key, const char* value)
  {
    object_.Set(key, Napi::String::New(env_, value));
    return *this;
  }

  Fields& vec(const char* key, const puara_gestures::Coord3D& v)
  {
    return vec(key, v.x, v.y, v.z);
  }

  template <typename... Numbers>
    requires(std::is_arithmetic_v<Numbers> && ...)
  Fields& vec(const char* key, Numbers... numbers)
  {
    Napi::Array array = Napi::Array::New(env_, sizeof...(numbers));
    uint32_t i = 0;
    (array.Set(i++, Napi::Number::New(env_, static_cast<double>(numbers))), ...);
    object_.Set(key, array);
    return *this;
  }

  Fields& group(const char* key, const Fields& child)
  {
    object_.Set(key, child.object_);
    return *this;
  }

  Napi::Object object() const { return object_; }

private:
  Napi::Env env_;
  Napi::Object object_;
};

class Bank : public Napi::ObjectWrap<Bank>
{
public:
  static Napi::Function Init(Napi::Env env)
  {
    return DefineClass(
        env, "Bank",
        {
            InstanceMethod<&Bank::Update>("update"),
            InstanceMethod<&Bank::Input>("input"),
            InstanceMethod<&Bank::CommandErrors>("commandErrors"),
            InstanceMethod<&Bank::SetParams>("setParams"),
            InstanceMethod<&Bank::Anchor>("anchor"),
        });
  }

  explicit Bank(const Napi::CallbackInfo& info)
      : Napi::ObjectWrap<Bank>(info)
  {
    // The constants without a control on the dashboard. The bridge passes all
    // the others, with their defaults (NATIVE_PARAMS in
    // src/shared/native-gestures.js).
    segmenter_.minActiveSamples = 3;
    segmenter_.minSilentSamples = 5;

    for(std::size_t i = 0; i < kComboButtons.size(); i++)
      buttonSymbols_[i] = combo_.symbol(kComboButtons[i]);
    for(const PhraseInput& event : phraseEvents())
      phrase_.symbol(event.name, puara_gestures::Combo::Event);
    for(const PhraseInput& state : phraseStates())
      phrase_.symbol(state.name, puara_gestures::Combo::State);
    zoneGroup_ = phrase_.group("zone", kMaxZones);

    if(info.Length() > 0 && info[0].IsObject())
    {
      Napi::Object params = info[0].As<Napi::Object>();
      applyParams(params);
      addCommands(params, "comboCommands", combo_);
      addCommands(params, "phraseCommands", phrase_);
    }
  }

private:
  // Reads { name: sequence }, in the order of the file, which is the order of
  // priority. Only the constructor calls it, so the commands of a phone are
  // those of config/puara.yaml when it joined.
  void addCommands(
      const Napi::Object& params, const char* key, puara_gestures::Combo& combo)
  {
    Napi::Value value = params.Get(key);
    if(!value.IsObject())
      return;
    Napi::Object commands = value.As<Napi::Object>();
    Napi::Array names = commands.GetPropertyNames();
    for(uint32_t i = 0; i < names.Length(); i++)
    {
      const std::string name = names.Get(i).ToString().Utf8Value();
      // ToString: YAML reads an unquoted 66 as a number
      const std::string sequence = commands.Get(name).ToString().Utf8Value();
      const int position = combo.add(name.c_str(), sequence.c_str());
      if(position < 0)
        commandErrors_.push_back(
            std::string(key) + "." + name + " (" + sequence + "): "
            + describeError(position));
    }
  }

  // The commands that Combo refused, one text per command.
  Napi::Value CommandErrors(const Napi::CallbackInfo& info)
  {
    Napi::Array errors = Napi::Array::New(info.Env(), commandErrors_.size());
    for(uint32_t i = 0; i < commandErrors_.size(); i++)
      errors.Set(i, Napi::String::New(info.Env(), commandErrors_[i]));
    return errors;
  }

  // Every settable constant, so the dashboard can retune a descriptor live the
  // way it already retunes the JS ports. Names match the C++ members.
  void applyParams(const Napi::Object& params)
  {
    readInto(params, "impactThreshold", impact_.threshold);
    readInto(params, "impactReleaseThreshold", impact_.releaseThreshold);
    readInto(params, "impactMinInterval", impact_.minInterval);
    readInto(params, "envelopeAttack", envelope_.attack);
    readInto(params, "envelopeRelease", envelope_.release);
    readInto(params, "stillnessThreshold", stillness_.threshold);
    readInto(params, "stillnessSettleTime", stillness_.settleTime);
    readInto(params, "segmenterOnThreshold", segmenter_.onThreshold);
    readInto(params, "segmenterOffThreshold", segmenter_.offThreshold);
    readInto(params, "freefallThreshold", freefall_.threshold);
    readInto(params, "rhythmSmoothing", rhythm_.smoothing);
    readInto(params, "rhythmTimeout", rhythm_.timeout);
    readInto(params, "ribbonTapMaxTime", ribbon_.tapMaxTime);
    readInto(params, "ribbonTapMaxTravel", ribbon_.tapMaxTravel);
    readInto(params, "zonesCount", zones_.count);
    zones_.count = std::clamp(zones_.count, 1, kMaxZones);
    readInto(params, "zonesHysteresis", zones_.hysteresisRatio);

    // One control per 3-axis descriptor: the phone has no reason to tune an axis
    // on its own, and the dashboard would need three widgets to say so.
    const double deadzone = numberAt(params, "spinDeadzone", spin_.x.deadzone);
    spin_.x.deadzone = spin_.y.deadzone = spin_.z.deadzone = deadzone;

    // shake/jab/button keep the names the dashboard already uses for the JS ports
    const double shakeThreshold = numberAt(params, "shakeThreshold", shake_.x.threshold);
    shake_.x.threshold = shake_.y.threshold = shake_.z.threshold = shakeThreshold;
    const double jabThreshold = numberAt(params, "jabThreshold", jab_.x.threshold);
    jab_.x.threshold = jab_.y.threshold = jab_.z.threshold = jabThreshold;

    readInto(params, "buttonCountInterval", button_.countInterval);
    readInto(params, "buttonHoldInterval", button_.holdInterval);

    // one refractory time for the three jab axes, like the threshold
    unsigned long jabMinInterval = jab_.x.minInterval;
    readInto(params, "jabMinInterval", jabMinInterval);
    jab_.x.minInterval = jab_.y.minInterval = jab_.z.minInterval = jabMinInterval;

    rhythm_.estimateTimeSignature
        = flagAt(params, "rhythmEstimateTimeSignature", rhythm_.estimateTimeSignature);

    // 0 points with the top edge of the phone (a remote control), 1 with its
    // back camera
    const bool camera = flagAt(params, "pointerAxis", pointer_.axis.z < -0.5);
    pointer_.axis = camera ? puara_gestures::Coord3D{0.0, 0.0, -1.0}
                           : puara_gestures::Coord3D{0.0, 1.0, 0.0};
    readInto(params, "pointerSmoothing", pointer_.smoothing);

    readInto(params, "domeRadius", dome_.radius);
    readInto(params, "domeFov", dome_.fov);
    readInto(params, "domeEyeX", dome_.eye.x);
    readInto(params, "domeEyeY", dome_.eye.y);
    readInto(params, "domeEyeZ", dome_.eye.z);

    // the screen faces the user, straight ahead of the hand
    readInto(params, "screenDistance", screen_.center.y);
    readInto(params, "screenWidth", screen_.width);
    readInto(params, "screenHeight", screen_.height);

    readInto(params, "sweepThreshold", sweep_.threshold);
    readInto(params, "sweepWindowMs", sweep_.windowMs);
    readInto(params, "sweepSmoothMs", sweep_.smoothMs);
    readInto(params, "sweepMinInterval", sweep_.minInterval);
    // 1 up only, -1 down only, 0 both
    const double watch = numberAt(params, "sweepWatch", static_cast<double>(sweep_.watch));
    sweep_.watch = watch > 0.5    ? puara_gestures::Sweep::Up
                   : watch < -0.5 ? puara_gestures::Sweep::Down
                                  : puara_gestures::Sweep::Both;

    readInto(params, "comboGapMs", combo_.gapMs);
    readInto(params, "comboWindowMs", combo_.windowMs);
    readInto(params, "comboChargeMs", combo_.chargeMs);
    readInto(params, "comboSimultaneousMs", combo_.simultaneousMs);
    readInto(params, "comboMinInterval", combo_.minInterval);
    combo_.allowNoise = flagAt(params, "comboAllowNoise", combo_.allowNoise);
    combo_.lenientDiagonals
        = flagAt(params, "comboLenientDiagonals", combo_.lenientDiagonals);
    readInto(params, "comboStickDeadzone", stick_.deadzone);
    readInto(params, "phraseGapMs", phrase_.gapMs);
    readInto(params, "phraseWindowMs", phrase_.windowMs);
    readInto(params, "phraseChargeMs", phrase_.chargeMs);
  }

  Napi::Value SetParams(const Napi::CallbackInfo& info)
  {
    if(info.Length() > 0 && info[0].IsObject())
      applyParams(info[0].As<Napi::Object>());
    return info.Env().Undefined();
  }

  // MultiTouch measures pinch/twist against a reference pair, which has to be
  // re-taken when a new two-finger gesture starts.
  Napi::Value Anchor(const Napi::CallbackInfo& info)
  {
    multitouch_.anchor();
    return info.Env().Undefined();
  }

  // The buttons and values of the phone's surface, by name. The bridge calls it
  // for each change, so Combo times an input when it arrives and keeps a press
  // shorter than a tick. A button missing from the object is released, which
  // also covers a phone that leaves its surface.
  Napi::Value Input(const Napi::CallbackInfo& info)
  {
    if(info.Length() < 1 || !info[0].IsObject())
      throw Napi::TypeError::New(info.Env(), "input(controls) expects an object");
    const Napi::Object controls = info[0].As<Napi::Object>();
    calibrateLevel(controls);
    calibratePointer(controls);
    playCombo(controls);
    return info.Env().Undefined();
  }

  // A press of `tare` makes the current pose of the phone the level one. The
  // pointer keeps its own calibration.
  void calibrateLevel(const Napi::Object& controls)
  {
    const bool tare = flagAt(controls, "tare", false);
    if(tare && !tareHeld_)
    {
      tiltRoll_.tare();
      tilt_.tare();
      roll_.tare();
      mahony_.tare();
    }
    tareHeld_ = tare;
  }

  // Browsers start alpha at an arbitrary heading, so Pointer needs a
  // calibration, and so does a filter without a magnetometer. A press of
  // `centre` gives the current direction azimuth 0 and yaw 0. Holding `align`
  // freezes the pointer, and its release maps the phone's aim onto the frozen
  // cursor.
  void calibratePointer(const Napi::Object& controls)
  {
    const bool centre = flagAt(controls, "centre", false);
    if(centre && !centreHeld_)
    {
      pointer_.center(0.0);
      mahony_.center();
    }
    centreHeld_ = centre;

    const bool align = flagAt(controls, "align", false);
    if(align && !pointer_.aligning)
      pointer_.beginAlign();
    else if(!align)
      pointer_.endAlign();
  }

  void playCombo(const Napi::Object& controls)
  {
    // The d-pad wins over the stick while one of its arms is held.
    dpad_.update(
        flagAt(controls, "dpad/up", false), flagAt(controls, "dpad/down", false),
        flagAt(controls, "dpad/left", false), flagAt(controls, "dpad/right", false));
    const puara_gestures::Coord2D position = pairIn(controls.Get("stick/left"));
    stick_.update(position.x, position.y);
    direction_ = dpad_.value != 5 ? dpad_.value : stick_.value;
    combo_.direction(direction_);

    for(std::size_t i = 0; i < kComboButtons.size(); i++)
    {
      if(flagAt(controls, kComboButtons[i], false))
        combo_.press(buttonSymbols_[i]);
      else
        combo_.release(buttonSymbols_[i]);
    }
  }

  Napi::Value Update(const Napi::CallbackInfo& info)
  {
    Napi::Env env = info.Env();
    if(info.Length() < 1 || !info[0].IsObject())
      throw Napi::TypeError::New(env, "update(frame) expects an object");

    const Frame frame = readFrame(info[0].As<Napi::Object>());
    const double seconds = secondsSinceLastUpdate();
    updateMovement(frame);
    updateOrientation(frame, seconds);
    updatePointing(frame, seconds);
    updateTouch(frame);
    // The inputs of the surface since the last tick, then the gestures of this one.
    combo_.update();
    updatePhrase(frame);
    return describe(env, frame);
  }

  // 0 on the first update.
  double secondsSinceLastUpdate()
  {
    const auto now = std::chrono::steady_clock::now();
    const std::chrono::duration<double> elapsed = now - lastUpdate_.value_or(now);
    lastUpdate_ = now;
    return elapsed.count();
  }

  // Gravity-free acceleration, from a running estimate of gravity.
  puara_gestures::Coord3D withoutGravity(const puara_gestures::Coord3D& accel)
  {
    if(!gravitySeeded_)
      gravity_ = accel;
    gravitySeeded_ = true;
    gravity_.x += (accel.x - gravity_.x) * kGravityAlpha;
    gravity_.y += (accel.y - gravity_.y) * kGravityAlpha;
    gravity_.z += (accel.z - gravity_.z) * kGravityAlpha;
    return {accel.x - gravity_.x, accel.y - gravity_.y, accel.z - gravity_.z};
  }

  void updateMovement(const Frame& frame)
  {
    const puara_gestures::Coord3D movement = withoutGravity(frame.accel);
    shake_.update(movement);
    jab_.update(movement);

    const double activity = magnitude(movement);
    envelope_.update(activity);
    impact_.update(activity);
    stillness_.update(activity);
    segmenter_.update(activity);
    derivative_.update(activity);

    // Free fall needs the total: a weightless phone reads about 0.
    freefall_.update(magnitude(frame.accel));
  }

  void updateOrientation(const Frame& frame, double seconds)
  {
    spin_.update(frame.gyro);
    tiltRoll_.update(frame.accel);
    tiltAngle_ = tilt_.tilt(frame.accel, frame.rotationRate(), seconds);
    rollAngle_ = roll_.roll(frame.accel, frame.rotationRate(), seconds);
    mahony_.startOrUpdate({frame.accel, frame.rotationRate(), {}}, seconds, true);
  }

  void updatePointing(const Frame& frame, double seconds)
  {
    const auto& [alpha, beta, gamma] = frame.orientation;
    pointer_.updateW3C(alpha, beta, gamma, seconds);
    dome_.update(pointer_.direction);
    screen_.update(pointer_.direction);
    // A raise or a drop of the arm, in degrees.
    sweep_.update(pointer_.elevation);
  }

  void updateTouch(const Frame& frame)
  {
    // The touch surface stands for a button. Rhythm reads each touch, because
    // Button reports a tap late and joins the quick ones into one double tap.
    const int button = frame.touched() ? 1 : 0;
    button_.update(button);
    rhythm_.update(button);
    ribbon_.update(frame.primary.x, frame.touched());
    // No finger, no zone: the next touch starts again without hysteresis.
    if(frame.touched())
      zones_.update(frame.primary.x);
    else
      zones_.reset();
    brushRubX_.update(frame.primary.x);
    brushRubY_.update(frame.primary.y);

    const bool pair = frame.touchCount > 1;
    // A new pair of fingers starts with reset(), so that the first update takes
    // the reference. anchor() would keep the geometry of the previous pair.
    if(pair && !pairHeld_)
      multitouch_.reset();
    if(pair)
      multitouch_.update(frame.primary, frame.secondary);
    pairHeld_ = pair;
  }

  // A gesture that phrases can name, and whether it happens in this tick.
  struct PhraseInput
  {
    const char* name;
    bool (*happens)(const Bank&);
  };

  // True on the tick where a jab or a sweep starts in this direction.
  template <typename Detector>
  static bool fires(const Detector& detector, int direction)
  {
    return detector.trigger && detector.direction == direction;
  }

  // Gestures without duration.
  static const std::array<PhraseInput, 11>& phraseEvents()
  {
    static const std::array<PhraseInput, 11> events{{
        {"jabX+", [](const Bank& bank) { return fires(bank.jab_.x, 1); }},
        {"jabX-", [](const Bank& bank) { return fires(bank.jab_.x, -1); }},
        {"jabY+", [](const Bank& bank) { return fires(bank.jab_.y, 1); }},
        {"jabY-", [](const Bank& bank) { return fires(bank.jab_.y, -1); }},
        {"jabZ+", [](const Bank& bank) { return fires(bank.jab_.z, 1); }},
        {"jabZ-", [](const Bank& bank) { return fires(bank.jab_.z, -1); }},
        {"sweepUp", [](const Bank& bank) { return fires(bank.sweep_, 1); }},
        {"sweepDown", [](const Bank& bank) { return fires(bank.sweep_, -1); }},
        {"tap", [](const Bank& bank) { return bank.button_.tap > 0; }},
        {"doubletap", [](const Bank& bank) { return bank.button_.doubleTap > 0; }},
        {"tripletap", [](const Bank& bank) { return bank.button_.tripleTap > 0; }},
    }};
    return events;
  }

  // Gestures that last, which a phrase can hold.
  static const std::array<PhraseInput, 2>& phraseStates()
  {
    static const std::array<PhraseInput, 2> states{{
        {"touch", [](const Bank& bank) { return bank.button_.press; }},
        {"still", [](const Bank& bank) { return bank.stillness_.still; }},
    }};
    return states;
  }

  void updatePhrase(const Frame& frame)
  {
    // symbol() returns the id of a name that is already registered.
    for(const PhraseInput& event : phraseEvents())
      if(event.happens(*this))
        phrase_.event(phrase_.symbol(event.name));
    for(const PhraseInput& state : phraseStates())
    {
      if(state.happens(*this))
        phrase_.press(phrase_.symbol(state.name));
      else
        phrase_.release(phrase_.symbol(state.name));
    }
    // The height of the finger stands for the pressure of an instrument.
    phrase_.set(zoneGroup_, zones_.value, phrase_.now(), frame.primary.y);
    phrase_.update();
  }

  // `trigger` comes last, so a patch that waits for it has already received the
  // name, the speed, and the values of the command.
  static Fields describeCombo(Napi::Env env, const puara_gestures::Combo& combo)
  {
    Fields fields(env);
    fields.num("index", combo.index)
        .text("name", combo.name())
        .num("speed", combo.speed)
        .num("durationMs", static_cast<double>(combo.durationMs))
        .num("count", combo.count)
        .num("progress", combo.progress)
        .num("progressIndex", combo.progressIndex)
        .vec("values", combo.value(0), combo.value(1), combo.value(2), combo.value(3))
        .flag("trigger", combo.trigger);
    return fields;
  }

  // One object per tick. Keys are the OSC leaf names the bridge emits, so the
  // namespace and this function are read side by side.
  Napi::Object describe(Napi::Env env, const Frame& frame)
  {
    const auto shake = shake_.current_value();
    const auto jab = jab_.current_value();
    const puara_gestures::Quaternion q = mahony_.getQuaternion();
    double rollDegrees = 0.0, pitchDegrees = 0.0, yawDegrees = 0.0;
    mahony_.getEulerDegrees(rollDegrees, pitchDegrees, yawDegrees);

    Fields out(env);
    out.vec("shake", shake.x, shake.y, shake.z)
        .vec("jab", jab.x, jab.y, jab.z)
        // The jab events (one trigger per jab). `jab` above keeps the address
        // of the JS port it is compared with.
        .group(
            "jabEvent",
            Fields(env)
                .flag("trigger", jab_.triggered())
                .num("strongest", jab_.strongest())
                .num("magnitude", jab_.magnitude())
                .vec("direction", jab_.x.direction, jab_.y.direction, jab_.z.direction)
                .vec("intensity", jab_.x.intensity, jab_.y.intensity, jab_.z.intensity)
                .vec("count", jab_.x.count, jab_.y.count, jab_.z.count))
        .num("envelope", envelope_.current_value())
        .group(
            "impact", Fields(env)
                          .flag("strike", impact_.strike)
                          .num("intensity", impact_.intensity)
                          .num("count", impact_.count))
        .group(
            "stillness", Fields(env)
                             .flag("still", stillness_.still)
                             .flag("settled", stillness_.settled)
                             .num("stillTime", stillness_.stillTime))
        .group(
            "segmenter", Fields(env)
                             .flag("active", segmenter_.active)
                             .flag("onset", segmenter_.onset)
                             .flag("offset", segmenter_.offset)
                             .num("duration", segmenter_.duration)
                             .num("count", segmenter_.count))
        .group(
            "freefall", Fields(env)
                            .flag("freefall", freefall_.freefall)
                            .flag("onset", freefall_.onset)
                            .flag("landed", freefall_.landed)
                            .num("fallTime", freefall_.fallTime))
        .group(
            "derivative", Fields(env)
                              .num("velocity", derivative_.velocity)
                              .num("acceleration", derivative_.acceleration)
                              .num("jerk", derivative_.jerk))
        .group(
            "spin",
            Fields(env)
                .vec("velocity", spin_.x.velocity, spin_.y.velocity, spin_.z.velocity)
                .vec("angle", spin_.x.angle, spin_.y.angle, spin_.z.angle)
                .vec(
                    "revolutions", spin_.x.revolutions, spin_.y.revolutions,
                    spin_.z.revolutions)
                .vec(
                    "turns", static_cast<double>(spin_.x.turns),
                    static_cast<double>(spin_.y.turns), static_cast<double>(spin_.z.turns))
                .vec(
                    "direction", spin_.x.direction, spin_.y.direction, spin_.z.direction))
        .group(
            "orientation", Fields(env)
                               .num("tilt", tiltRoll_.current_tilt_value())
                               .num("roll", tiltRoll_.current_roll_value()))
        .num("tilt", tiltAngle_)
        .num("roll", rollAngle_)
        .group(
            "mahony", Fields(env)
                          .vec("quaternion", q.w, q.x, q.y, q.z)
                          .vec("ypr", yawDegrees, pitchDegrees, rollDegrees))
        .group(
            "rhythm", Fields(env)
                          .flag("onset", rhythm_.onset)
                          .num("onsetCount", rhythm_.onsetCount)
                          .num("interval", rhythm_.interval)
                          .num("frequency", rhythm_.frequency)
                          .num("period", rhythm_.period)
                          .num("tempo", rhythm_.tempo)
                          .num("figure", rhythm_.figure)
                          .num("subdivision", rhythm_.subdivision)
                          .num("beat", rhythm_.beat)
                          .num("bar", rhythm_.bar)
                          .vec(
                              "timeSignature", rhythm_.timeSignatureNumerator,
                              rhythm_.timeSignatureDenominator))
        .group(
            "ribbon", Fields(env)
                          .num("position", ribbon_.position)
                          .num("velocity", ribbon_.velocity)
                          .num("direction", ribbon_.direction)
                          .flag("touched", ribbon_.touched)
                          .flag("tap", ribbon_.tap))
        .group(
            "zones", Fields(env).num("value", zones_.value).flag("changed", zones_.changed))
        .group(
            "multitouch", Fields(env)
                              .num("distance", multitouch_.distance)
                              .num("scale", multitouch_.scale)
                              .num("spread", multitouch_.spread)
                              .num("rotation", multitouch_.rotation)
                              .num("angle", multitouch_.angle)
                              .num("distanceDelta", multitouch_.distanceDelta)
                              .num("rotationDelta", multitouch_.rotationDelta)
                              .flag("engaged", frame.touchCount > 1))
        .group(
            "button", Fields(env)
                          .num("count", button_.count)
                          .flag("press", button_.press)
                          .flag("tap", button_.tap > 0)
                          .flag("doubleTap", button_.doubleTap > 0)
                          .flag("tripleTap", button_.tripleTap > 0)
                          .flag("hold", button_.hold)
                          .num("pressTime", button_.pressTime))
        .vec("brush", brushRubX_.brush.value, brushRubY_.brush.value)
        .vec("rub", brushRubX_.rub.value, brushRubY_.rub.value)
        .group(
            "pointer", Fields(env)
                           .vec("direction", pointer_.direction)
                           .num("azimuth", pointer_.azimuth)
                           .num("elevation", pointer_.elevation)
                           .vec("rawDirection", pointer_.rawDirection)
                           .flag("aligning", pointer_.aligning))
        .group(
            "dome", Fields(env)
                        .flag("hit", dome_.hit)
                        .num("azimuth", dome_.azimuth)
                        .num("elevation", dome_.elevation)
                        .vec("fisheye", dome_.fisheye.x, dome_.fisheye.y)
                        .vec("equirect", dome_.equirect.x, dome_.equirect.y))
        .group(
            "screen", Fields(env)
                          .flag("hit", screen_.hit)
                          .flag("inside", screen_.inside)
                          .vec("position", screen_.position.x, screen_.position.y))
        .group(
            "sweep", Fields(env)
                         .flag("trigger", sweep_.trigger)
                         .num("direction", sweep_.direction)
                         .num("intensity", sweep_.intensity)
                         .num("count", sweep_.count)
                         .num("smoothed", sweep_.smoothed))
        .group("numpad", Fields(env).num("direction", direction_))
        .group("combo", describeCombo(env, combo_))
        .group("phrase", describeCombo(env, phrase_));

    return out.object();
  }

  puara_gestures::Shake3D shake_;
  puara_gestures::Jab3D jab_;
  puara_gestures::Spin3D spin_;
  puara_gestures::Envelope envelope_;
  puara_gestures::Impact impact_;
  puara_gestures::Stillness stillness_;
  puara_gestures::Segmenter segmenter_;
  puara_gestures::Freefall freefall_;
  puara_gestures::Derivative derivative_;
  puara_gestures::Rhythm rhythm_;
  puara_gestures::MultiTouch multitouch_;
  puara_gestures::Ribbon ribbon_;
  puara_gestures::utils::Zones zones_;
  puara_gestures::Tilt_Roll tiltRoll_;
  puara_gestures::Tilt tilt_;
  puara_gestures::Roll roll_;
  double tiltAngle_ = 0.0;
  double rollAngle_ = 0.0;
  puara_gestures::MahonyQuaternionFilter mahony_;
  puara_gestures::Button button_;
  puara_gestures::BrushRubDetector brushRubX_;
  puara_gestures::BrushRubDetector brushRubY_;
  puara_gestures::Pointer pointer_;
  puara_gestures::PointerSphere dome_;
  puara_gestures::PointerPlane screen_;
  puara_gestures::Sweep sweep_;
  puara_gestures::utils::Numpad dpad_;
  puara_gestures::utils::Numpad stick_;
  puara_gestures::Combo combo_;
  puara_gestures::Combo phrase_;

  std::array<int, kComboButtons.size()> buttonSymbols_{};
  int zoneGroup_ = -1;
  std::vector<std::string> commandErrors_;
  int direction_ = 5;

  std::optional<std::chrono::steady_clock::time_point> lastUpdate_;
  bool tareHeld_ = false;
  bool centreHeld_ = false;

  puara_gestures::Coord3D gravity_;
  bool gravitySeeded_ = false;
  bool pairHeld_ = false;
};

Napi::Object InitAll(Napi::Env env, Napi::Object exports)
{
  exports.Set("Bank", Bank::Init(env));
  return exports;
}

} // namespace

NODE_API_MODULE(puara_gestures, InitAll)
