// vr-pixel-refresher: fills both eyes of a VR headset, edge to edge, with
// slowly changing full-field colour, noise and moving bars. Meant to help
// temporary image retention on LCD panels fade, and to give uniform test
// fields for checking whether retention is there at all.
//
// OpenXR + Vulkan, no window. Everything is drawn with one full-screen
// triangle and scissor rectangles, including the menu text.

#define XR_USE_GRAPHICS_API_VULKAN
#include <vulkan/vulkan.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "font8x8_basic.h"

static const uint32_t kVertSpv[] =
#include "fullscreen.vert.inc"
    ;
static const uint32_t kFragSpv[] =
#include "pattern.frag.inc"
    ;

// ---------------------------------------------------------------- helpers

static void logf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    fputc('\n', stdout);
    fflush(stdout);
}

[[noreturn]] static void fail(const std::string& what) { throw std::runtime_error(what); }

static XrInstance g_instance = XR_NULL_HANDLE;

static void xrCheck(XrResult r, const char* what) {
    if (XR_SUCCEEDED(r)) return;
    char name[XR_MAX_RESULT_STRING_SIZE] = "";
    if (g_instance != XR_NULL_HANDLE) xrResultToString(g_instance, r, name);
    fail(std::string(what) + " failed: " + (name[0] ? name : std::to_string(r)));
}

static void vkCheck(VkResult r, const char* what) {
    if (r == VK_SUCCESS) return;
    fail(std::string(what) + " failed: VkResult " + std::to_string(r));
}

#define XR(call) xrCheck(call, #call)
#define VK(call) vkCheck(call, #call)

// Extension functions are not exported by the loader; they are looked up
// once the instance exists.
static PFN_xrGetVulkanGraphicsRequirements2KHR xrGetVulkanGraphicsRequirements2KHR = nullptr;
static PFN_xrCreateVulkanInstanceKHR xrCreateVulkanInstanceKHR = nullptr;
static PFN_xrGetVulkanGraphicsDevice2KHR xrGetVulkanGraphicsDevice2KHR = nullptr;
static PFN_xrCreateVulkanDeviceKHR xrCreateVulkanDeviceKHR = nullptr;
static PFN_xrGetDisplayRefreshRateFB xrGetDisplayRefreshRateFB = nullptr;


// The Steam Frame controllers have their own profile (with a D-pad), which
// the OpenXR headers do not know yet. Without it SteamVR presents them as
// Oculus Touch controllers and the D-pad arrives as X and Y.
static const char* const kFrameControllerExtension = "XR_VALVE_frame_controller_interaction";

// 0 = keep going, 1 = someone asked to quit, 2 = the runtime is done with us
static volatile std::sig_atomic_t g_quit = 0;
static void onSignal(int) { g_quit = 1; }

static const char* stateName(XrSessionState s) {
    switch (s) {
        case XR_SESSION_STATE_IDLE: return "idle";
        case XR_SESSION_STATE_READY: return "ready";
        case XR_SESSION_STATE_SYNCHRONIZED: return "synchronized (not visible)";
        case XR_SESSION_STATE_VISIBLE: return "visible (no input focus)";
        case XR_SESSION_STATE_FOCUSED: return "focused";
        case XR_SESSION_STATE_STOPPING: return "stopping";
        case XR_SESSION_STATE_LOSS_PENDING: return "loss pending";
        case XR_SESSION_STATE_EXITING: return "exiting";
        default: return "unknown";
    }
}

// ---------------------------------------------------------------- options

enum class Program { Wash, Noise, White, Test };

struct Options {
    Program program = Program::Wash;
    double minutes = 30.0;
    float brightness = 1.0f;
    bool noise = true;
    bool probe = false;
    bool direct = false;  // a mode was given on the command line: no menu
    bool minutesSet = false;
};

static const double kMaxMinutes = 1440.0;

static void usage() {
    puts("vr-pixel-refresher " APP_VERSION "\n"
         "\n"
         "Usage: vr-pixel-refresher                 open the menu in the headset\n"
         "       vr-pixel-refresher --mode MODE [--minutes N] [--brightness X] [--no-noise]\n"
         "       vr-pixel-refresher --probe\n"
         "\n"
         "Modes\n"
         "  wash   mostly white, with black, colours, noise and bars mixed in\n"
         "  noise  random on/off subpixels only\n"
         "  white  plain white field\n"
         "  test   uniform fields for spotting retention; trigger steps to the next one\n"
         "\n"
         "Options\n"
         "  --minutes N      stop after N minutes (default 30; 10 in test mode; max 1440)\n"
         "  --brightness X   scale the output, 0.1 to 1.0 (default 1.0)\n"
         "  --no-noise       leave the noise step out of wash\n"
         "  --probe          print what the OpenXR runtime reports and exit (shows nothing)\n"
         "\n"
         "Controls\n"
         "  menu:     stick or D-pad = move, trigger or A = select\n"
         "  running:  trigger or A = next pattern, B = back (to the menu, or quit with --mode)\n"
         "  Ctrl+C in the terminal also quits.\n"
         "\n"
         "Warning: the noise pattern flickers at pixel level. Do not use it, or look at it,\n"
         "if you are sensitive to flicker. The headset does not need to be on your head.");
}

static Options parseArgs(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto value = [&]() -> std::string {
            if (i + 1 >= argc) fail("missing value after " + a);
            return argv[++i];
        };
        if (a == "--help" || a == "-h") {
            usage();
            exit(0);
        } else if (a == "--version") {
            puts(APP_VERSION);
            exit(0);
        } else if (a == "--probe") {
            o.probe = true;
        } else if (a == "--no-noise") {
            o.noise = false;
        } else if (a == "--mode") {
            std::string m = value();
            if (m == "wash") o.program = Program::Wash;
            else if (m == "noise") o.program = Program::Noise;
            else if (m == "white") o.program = Program::White;
            else if (m == "test") o.program = Program::Test;
            else fail("unknown mode: " + m);
            o.direct = true;
        } else if (a == "--minutes") {
            o.minutes = std::clamp(atof(value().c_str()), 0.05, kMaxMinutes);
            o.minutesSet = true;
        } else if (a == "--brightness") {
            o.brightness = std::clamp((float)atof(value().c_str()), 0.1f, 1.0f);
        } else {
            fail("unknown option: " + a + " (try --help)");
        }
    }
    if (o.program == Program::Test && !o.minutesSet) o.minutes = 10.0;
    return o;
}

// ---------------------------------------------------------------- patterns

struct Rgb {
    float r, g, b;
};

struct Push {  // must match shaders/pattern.frag
    float color[4];
    float color2[4];
    float time;
    int32_t mode;
    int32_t frame;
    float bandPx;
};

enum Mode { kSolid = 0, kNoise = 1, kBars = 2 };

struct Phase {
    const char* name;
    Mode mode;
    Rgb color;
    double seconds;
};

static const Rgb kBlack{0, 0, 0};

// Weighted towards plain white, which is what display makers recommend for
// LCD image persistence (white, or white alternating with black). The noise,
// bars and primaries add variety; the grey at the end is for checking progress.
static const std::vector<Phase> kWash = {
    {"white", kSolid, {1, 1, 1}, 30}, {"black", kSolid, {0, 0, 0}, 6},
    {"white", kSolid, {1, 1, 1}, 30}, {"red", kSolid, {1, 0, 0}, 6},
    {"green", kSolid, {0, 1, 0}, 6},  {"blue", kSolid, {0, 0, 1}, 6},
    {"white", kSolid, {1, 1, 1}, 30}, {"noise", kNoise, {1, 1, 1}, 12},
    {"bars", kBars, {1, 1, 1}, 12},   {"white", kSolid, {1, 1, 1}, 30},
    {"grey", kSolid, {0.5f, 0.5f, 0.5f}, 8},
};
static const std::vector<Phase> kNoiseOnly = {{"noise", kNoise, {1, 1, 1}, 3600}};
static const std::vector<Phase> kWhiteOnly = {{"white", kSolid, {1, 1, 1}, 3600}};
// Test fields stay until the user steps on.
static const std::vector<Phase> kTest = {
    {"grey 50%", kSolid, {0.5f, 0.5f, 0.5f}, 1e9}, {"grey 25%", kSolid, {0.25f, 0.25f, 0.25f}, 1e9},
    {"white", kSolid, {1, 1, 1}, 1e9},             {"red", kSolid, {1, 0, 0}, 1e9},
    {"green", kSolid, {0, 1, 0}, 1e9},             {"blue", kSolid, {0, 0, 1}, 1e9},
    {"black", kSolid, {0, 0, 0}, 1e9},
};

static const double kFadeSeconds = 2.0;  // solid colours fade in, never snap

static float srgbToLinear(float v) {
    return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

// ---------------------------------------------------------------- menu

// The menu is a flat panel floating in front of the user. It is a static
// image, which is the very thing this tool exists to undo, so it is dim and
// the app closes by itself when the menu is left alone.
static const uint32_t kMenuW = 1280, kMenuH = 960;
static const double kMenuIdleSeconds = 180.0;
// A strip of text shown for a few seconds when a pattern starts, so it is
// clear that something is running and how to get out.
static const uint32_t kBannerH = 176;
static const double kBannerSeconds = 8.0;

enum class Item { Wash30, Wash60, Wash120, Wash240, Test, White60, Noise30, Brightness, Noise, Quit };
static const Item kItems[] = {Item::Wash30, Item::Wash60,  Item::Wash120,    Item::Wash240, Item::Test,
                              Item::White60, Item::Noise30, Item::Brightness, Item::Noise,   Item::Quit};
static const int kItemCount = (int)(sizeof(kItems) / sizeof(kItems[0]));

// ---------------------------------------------------------------- app

struct Target {  // a swapchain we draw into
    XrSwapchain handle = XR_NULL_HANDLE;
    uint32_t width = 0, height = 0;
    std::vector<VkImageView> views;
    std::vector<VkFramebuffer> framebuffers;
};

struct App {
    Options opt;

    XrInstance instance = XR_NULL_HANDLE;
    XrSystemId systemId = XR_NULL_SYSTEM_ID;
    XrSession session = XR_NULL_HANDLE;
    XrSpace viewSpace = XR_NULL_HANDLE, localSpace = XR_NULL_HANDLE;
    XrSessionState state = XR_SESSION_STATE_UNKNOWN;
    bool running = false;        // the session is running
    bool exitRequested = false;

    XrActionSet actionSet = XR_NULL_HANDLE;
    XrAction selectAction = XR_NULL_HANDLE, backAction = XR_NULL_HANDLE, moveAction = XR_NULL_HANDLE;
    XrAction upAction = XR_NULL_HANDLE, downAction = XR_NULL_HANDLE;
    bool hasFrameController = false;
    int stickLatch = 0;  // -1, 0, +1: where the stick was last time, for edge detection

    VkInstance vkInstance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    uint32_t queueFamily = 0;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkRenderPass renderPass = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    bool srgbFormat = false;

    std::vector<XrViewConfigurationView> viewConfigs;
    std::vector<Target> eyes;
    Target menuTarget;

    // what is on screen
    bool inMenu = true;
    int menuIndex = 0;
    double menuSince = 0;  // last time the user did something in the menu

    // pattern state
    std::vector<Phase> phases;
    size_t phaseIndex = 0;
    double phaseStart = 0;  // seconds on the app clock
    double runStart = 0, runLimit = 0;
    std::string runTitle;
    double lastReport = 0;
    Rgb fadeFrom = kBlack;
    Rgb lastColor = kBlack;
    int32_t frameCount = 0;
    std::vector<XrSwapchain> acquired;  // images taken this frame, to give back
    bool hasRefreshRate = false;
    float refreshRate = 0;       // what the runtime reports, 0 if unknown
    double renderSeconds = 0;    // time between the first and the last rendered frame
    double firstFrameAt = -1;
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();

    double now() const {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    }
    float encode(float v) const { return srgbFormat ? srgbToLinear(v) : v; }

    void createInstance();
    void probe();
    void createVulkan();
    void createSession();
    void createActions();
    Target createTarget(uint32_t width, uint32_t height);
    void createSwapchains();
    void createPipeline();
    void logProfiles();
    void pollEvents();
    void pollActions();

    void startProgram(Program p, double minutes, const std::string& title);
    void stopProgram(const char* why);
    void nextPhase(double t, bool byUser);
    Push currentPush(double t);

    std::string itemLabel(Item it) const;
    void activate(Item it);
    void moveMenu(int delta);

    void beginDrawing();
    void draw(Target& target, const std::function<void()>& body);
    void finishDrawing();
    void pushSolid(Rgb c);
    void fillRect(const Target& t, int x, int y, int w, int h);
    void drawText(const Target& t, int x, int y, int scale, const std::string& s);
    void drawMenu();
    void drawBanner();

    void frame();
    void run();
    void destroy();
};

// ------------------------------------------------------------ setup

void App::createInstance() {
    uint32_t n = 0;
    XR(xrEnumerateInstanceExtensionProperties(nullptr, 0, &n, nullptr));
    std::vector<XrExtensionProperties> exts(n, {XR_TYPE_EXTENSION_PROPERTIES});
    XR(xrEnumerateInstanceExtensionProperties(nullptr, n, &n, exts.data()));
    bool hasVulkan2 = false;
    for (auto& e : exts) {
        if (!strcmp(e.extensionName, XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME)) hasVulkan2 = true;
        if (!strcmp(e.extensionName, kFrameControllerExtension)) hasFrameController = true;
        if (!strcmp(e.extensionName, XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME)) hasRefreshRate = true;
    }
    if (!hasVulkan2) fail("the OpenXR runtime does not offer " XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME);

    std::vector<const char*> enabled = {XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME};
    if (hasFrameController) enabled.push_back(kFrameControllerExtension);
    if (hasRefreshRate) enabled.push_back(XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
    XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
    strncpy(ci.applicationInfo.applicationName, "vr-pixel-refresher", XR_MAX_APPLICATION_NAME_SIZE - 1);
    ci.applicationInfo.applicationVersion = 1;
    ci.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    ci.enabledExtensionCount = (uint32_t)enabled.size();
    ci.enabledExtensionNames = enabled.data();
    XrResult r = xrCreateInstance(&ci, &instance);
    if (XR_FAILED(r)) fail("xrCreateInstance failed (" + std::to_string(r) + "). Is the VR runtime running?");
    g_instance = instance;

#define LOAD(fn) XR(xrGetInstanceProcAddr(instance, #fn, (PFN_xrVoidFunction*)&fn))
    LOAD(xrGetVulkanGraphicsRequirements2KHR);
    LOAD(xrCreateVulkanInstanceKHR);
    LOAD(xrGetVulkanGraphicsDevice2KHR);
    LOAD(xrCreateVulkanDeviceKHR);
    if (hasRefreshRate) {
        LOAD(xrGetDisplayRefreshRateFB);
    }
#undef LOAD

    XrInstanceProperties ip{XR_TYPE_INSTANCE_PROPERTIES};
    XR(xrGetInstanceProperties(instance, &ip));
    logf("runtime: %s %u.%u.%u", ip.runtimeName, XR_VERSION_MAJOR(ip.runtimeVersion),
         XR_VERSION_MINOR(ip.runtimeVersion), XR_VERSION_PATCH(ip.runtimeVersion));

    XrSystemGetInfo si{XR_TYPE_SYSTEM_GET_INFO};
    si.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    r = xrGetSystem(instance, &si, &systemId);
    if (XR_FAILED(r)) fail("no headset found (xrGetSystem: " + std::to_string(r) + ")");

    XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES};
    XR(xrGetSystemProperties(instance, systemId, &sp));
    logf("headset: %s", sp.systemName);

    XR(xrEnumerateViewConfigurationViews(instance, systemId, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &n,
                                         nullptr));
    viewConfigs.assign(n, {XR_TYPE_VIEW_CONFIGURATION_VIEW});
    XR(xrEnumerateViewConfigurationViews(instance, systemId, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, n, &n,
                                         viewConfigs.data()));
    for (size_t i = 0; i < viewConfigs.size(); i++)
        logf("eye %zu: recommended %ux%u, max %ux%u", i, viewConfigs[i].recommendedImageRectWidth,
             viewConfigs[i].recommendedImageRectHeight, viewConfigs[i].maxImageRectWidth,
             viewConfigs[i].maxImageRectHeight);
}

void App::probe() {
    XrGraphicsRequirementsVulkan2KHR req{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR};
    XR(xrGetVulkanGraphicsRequirements2KHR(instance, systemId, &req));
    logf("vulkan: min %u.%u, max %u.%u", XR_VERSION_MAJOR(req.minApiVersionSupported),
         XR_VERSION_MINOR(req.minApiVersionSupported), XR_VERSION_MAJOR(req.maxApiVersionSupported),
         XR_VERSION_MINOR(req.maxApiVersionSupported));
    logf("probe ok (no session was started, nothing was shown)");
}

void App::createVulkan() {
    XrGraphicsRequirementsVulkan2KHR req{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR};
    XR(xrGetVulkanGraphicsRequirements2KHR(instance, systemId, &req));
    uint32_t api = VK_API_VERSION_1_1;
    uint32_t minApi = VK_MAKE_API_VERSION(0, XR_VERSION_MAJOR(req.minApiVersionSupported),
                                          XR_VERSION_MINOR(req.minApiVersionSupported), 0);
    if (minApi > api) api = minApi;

    VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    ai.pApplicationName = "vr-pixel-refresher";
    ai.apiVersion = api;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &ai;

    XrVulkanInstanceCreateInfoKHR xici{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
    xici.systemId = systemId;
    xici.pfnGetInstanceProcAddr = &vkGetInstanceProcAddr;
    xici.vulkanCreateInfo = &ici;
    VkResult vr = VK_SUCCESS;
    XR(xrCreateVulkanInstanceKHR(instance, &xici, &vkInstance, &vr));
    vkCheck(vr, "vkCreateInstance (through OpenXR)");

    XrVulkanGraphicsDeviceGetInfoKHR gi{XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
    gi.systemId = systemId;
    gi.vulkanInstance = vkInstance;
    XR(xrGetVulkanGraphicsDevice2KHR(instance, &gi, &physical));

    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(physical, &props);
    logf("gpu: %s", props.deviceName);

    uint32_t n = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &n, nullptr);
    std::vector<VkQueueFamilyProperties> families(n);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &n, families.data());
    bool found = false;
    for (uint32_t i = 0; i < n && !found; i++)
        if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            queueFamily = i;
            found = true;
        }
    if (!found) fail("no graphics queue on the GPU");

    float priority = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = queueFamily;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;

    XrVulkanDeviceCreateInfoKHR xdci{XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
    xdci.systemId = systemId;
    xdci.pfnGetInstanceProcAddr = &vkGetInstanceProcAddr;
    xdci.vulkanPhysicalDevice = physical;
    xdci.vulkanCreateInfo = &dci;
    XR(xrCreateVulkanDeviceKHR(instance, &xdci, &device, &vr));
    vkCheck(vr, "vkCreateDevice (through OpenXR)");
    vkGetDeviceQueue(device, queueFamily, 0, &queue);

    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = queueFamily;
    VK(vkCreateCommandPool(device, &pci, nullptr, &pool));
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VK(vkAllocateCommandBuffers(device, &cai, &cmd));
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VK(vkCreateFence(device, &fci, nullptr, &fence));
}

void App::createActions() {
    XrActionSetCreateInfo asci{XR_TYPE_ACTION_SET_CREATE_INFO};
    strcpy(asci.actionSetName, "main");
    strcpy(asci.localizedActionSetName, "Pixel refresher");
    XR(xrCreateActionSet(instance, &asci, &actionSet));

    auto makeAction = [&](const char* name, const char* label, XrActionType type, XrAction* out) {
        XrActionCreateInfo aci{XR_TYPE_ACTION_CREATE_INFO};
        aci.actionType = type;
        strcpy(aci.actionName, name);
        strcpy(aci.localizedActionName, label);
        XR(xrCreateAction(actionSet, &aci, out));
    };
    makeAction("select", "Select / next pattern", XR_ACTION_TYPE_BOOLEAN_INPUT, &selectAction);
    makeAction("back", "Back to menu", XR_ACTION_TYPE_BOOLEAN_INPUT, &backAction);
    makeAction("move", "Move up and down (stick)", XR_ACTION_TYPE_FLOAT_INPUT, &moveAction);
    makeAction("up", "Move up", XR_ACTION_TYPE_BOOLEAN_INPUT, &upAction);
    makeAction("down", "Move down", XR_ACTION_TYPE_BOOLEAN_INPUT, &downAction);

    auto path = [&](const char* s) {
        XrPath p = XR_NULL_PATH;
        XR(xrStringToPath(instance, s, &p));
        return p;
    };
    struct Binding {
        const char* profile;
        std::vector<const char*> select, back, move, up, down;
    };
    std::vector<Binding> bindings = {
        // Two buttons only: "menu" walks down the list in the menu and goes back while a pattern runs.
        {"/interaction_profiles/khr/simple_controller",
         {"/user/hand/left/input/select/click", "/user/hand/right/input/select/click"},
         {"/user/hand/left/input/menu/click", "/user/hand/right/input/menu/click"},
         {},
         {},
         {"/user/hand/left/input/menu/click", "/user/hand/right/input/menu/click"}},
        {"/interaction_profiles/valve/index_controller",
         {"/user/hand/left/input/trigger/click", "/user/hand/right/input/trigger/click",
          "/user/hand/left/input/a/click", "/user/hand/right/input/a/click"},
         {"/user/hand/left/input/b/click", "/user/hand/right/input/b/click"},
         {"/user/hand/left/input/thumbstick/y", "/user/hand/right/input/thumbstick/y"},
         {},
         {}},
        {"/interaction_profiles/oculus/touch_controller",
         {"/user/hand/left/input/trigger/value", "/user/hand/right/input/trigger/value",
          "/user/hand/right/input/a/click", "/user/hand/left/input/x/click"},
         {"/user/hand/right/input/b/click", "/user/hand/left/input/y/click", "/user/hand/left/input/menu/click"},
         {"/user/hand/left/input/thumbstick/y", "/user/hand/right/input/thumbstick/y"},
         {},
         {}},
    };
    if (hasFrameController)
        bindings.push_back({"/interaction_profiles/valve/frame_controller",
                            {"/user/hand/left/input/trigger/click", "/user/hand/right/input/trigger/click",
                             "/user/hand/right/input/a/click"},
                            {"/user/hand/right/input/b/click"},
                            {"/user/hand/left/input/thumbstick/y", "/user/hand/right/input/thumbstick/y"},
                            {"/user/hand/left/input/dpad_up/click"},
                            {"/user/hand/left/input/dpad_down/click"}});

    for (auto& b : bindings) {
        std::vector<XrActionSuggestedBinding> list;
        for (auto p : b.select) list.push_back({selectAction, path(p)});
        for (auto p : b.back) list.push_back({backAction, path(p)});
        for (auto p : b.move) list.push_back({moveAction, path(p)});
        for (auto p : b.up) list.push_back({upAction, path(p)});
        for (auto p : b.down) list.push_back({downAction, path(p)});
        XrInteractionProfileSuggestedBinding sb{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
        sb.interactionProfile = path(b.profile);
        sb.suggestedBindings = list.data();
        sb.countSuggestedBindings = (uint32_t)list.size();
        XrResult r = xrSuggestInteractionProfileBindings(instance, &sb);
        if (XR_FAILED(r)) logf("note: runtime refused bindings for %s (%d)", b.profile, r);
    }
}

void App::createSession() {
    XrGraphicsBindingVulkan2KHR gb{XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR};
    gb.instance = vkInstance;
    gb.physicalDevice = physical;
    gb.device = device;
    gb.queueFamilyIndex = queueFamily;
    gb.queueIndex = 0;
    XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
    sci.next = &gb;
    sci.systemId = systemId;
    XR(xrCreateSession(instance, &sci, &session));

    XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    attach.countActionSets = 1;
    attach.actionSets = &actionSet;
    XR(xrAttachSessionActionSets(session, &attach));

    // Head-locked space for the colour field: the image is glued to the
    // display, so the compositor has nothing to reproject and no black edges
    // appear when the head moves. The menu lives in the room instead.
    XrReferenceSpaceCreateInfo rsci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    rsci.poseInReferenceSpace.orientation.w = 1.0f;
    rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    XR(xrCreateReferenceSpace(session, &rsci, &viewSpace));
    rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    XR(xrCreateReferenceSpace(session, &rsci, &localSpace));

    // The refresh rate is the user's and the system's choice: it is only
    // reported here, never changed.
    if (hasRefreshRate && XR_SUCCEEDED(xrGetDisplayRefreshRateFB(session, &refreshRate)))
        logf("refresh rate: %.0f Hz", refreshRate);
}

Target App::createTarget(uint32_t width, uint32_t height) {
    Target t;
    t.width = width;
    t.height = height;

    XrSwapchainCreateInfo sci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    sci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
    sci.format = format;
    sci.sampleCount = 1;
    sci.width = width;
    sci.height = height;
    sci.faceCount = 1;
    sci.arraySize = 1;
    sci.mipCount = 1;
    XR(xrCreateSwapchain(session, &sci, &t.handle));

    uint32_t n = 0;
    XR(xrEnumerateSwapchainImages(t.handle, 0, &n, nullptr));
    std::vector<XrSwapchainImageVulkan2KHR> imgs(n, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR});
    XR(xrEnumerateSwapchainImages(t.handle, n, &n, (XrSwapchainImageBaseHeader*)imgs.data()));

    for (auto& img : imgs) {
        VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        ivci.image = img.image;
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = format;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView view;
        VK(vkCreateImageView(device, &ivci, nullptr, &view));
        t.views.push_back(view);

        VkFramebufferCreateInfo fbci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fbci.renderPass = renderPass;
        fbci.attachmentCount = 1;
        fbci.pAttachments = &view;
        fbci.width = width;
        fbci.height = height;
        fbci.layers = 1;
        VkFramebuffer fb;
        VK(vkCreateFramebuffer(device, &fbci, nullptr, &fb));
        t.framebuffers.push_back(fb);
    }
    return t;
}

void App::createSwapchains() {
    uint32_t n = 0;
    XR(xrEnumerateSwapchainFormats(session, 0, &n, nullptr));
    std::vector<int64_t> formats(n);
    XR(xrEnumerateSwapchainFormats(session, n, &n, formats.data()));

    const VkFormat wanted[] = {VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_UNORM,
                               VK_FORMAT_B8G8R8A8_UNORM};
    for (VkFormat w : wanted) {
        if (std::find(formats.begin(), formats.end(), (int64_t)w) != formats.end()) {
            format = w;
            break;
        }
    }
    if (format == VK_FORMAT_UNDEFINED) fail("the runtime offers no 8-bit RGBA swapchain format");
    srgbFormat = (format == VK_FORMAT_R8G8B8A8_SRGB || format == VK_FORMAT_B8G8R8A8_SRGB);
    logf("swapchain format: %d (%s)", (int)format, srgbFormat ? "sRGB" : "linear");

    VkAttachmentDescription att{};
    att.format = format;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;  // every draw starts by covering all pixels
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &ref;
    VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rpci.attachmentCount = 1;
    rpci.pAttachments = &att;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &sub;
    VK(vkCreateRenderPass(device, &rpci, nullptr, &renderPass));

    for (size_t i = 0; i < viewConfigs.size(); i++) {
        eyes.push_back(
            createTarget(viewConfigs[i].recommendedImageRectWidth, viewConfigs[i].recommendedImageRectHeight));
        logf("eye %zu: swapchain %ux%u, %zu images", i, eyes[i].width, eyes[i].height, eyes[i].views.size());
    }
    menuTarget = createTarget(kMenuW, kMenuH);
}

void App::createPipeline() {
    auto module = [&](const uint32_t* code, size_t bytes) {
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = bytes;
        ci.pCode = code;
        VkShaderModule m;
        VK(vkCreateShaderModule(device, &ci, nullptr, &m));
        return m;
    };
    VkShaderModule vert = module(kVertSpv, sizeof(kVertSpv));
    VkShaderModule frag = module(kFragSpv, sizeof(kFragSpv));

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName = "main";

    VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo lci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    lci.pushConstantRangeCount = 1;
    lci.pPushConstantRanges = &range;
    VK(vkCreatePipelineLayout(device, &lci, nullptr, &layout));

    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba{};
    cba.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;
    VkDynamicState dynamics[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dynamics;

    VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pci.stageCount = 2;
    pci.pStages = stages;
    pci.pVertexInputState = &vi;
    pci.pInputAssemblyState = &ia;
    pci.pViewportState = &vp;
    pci.pRasterizationState = &rs;
    pci.pMultisampleState = &ms;
    pci.pColorBlendState = &cb;
    pci.pDynamicState = &ds;
    pci.layout = layout;
    pci.renderPass = renderPass;
    VK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pci, nullptr, &pipeline));

    vkDestroyShaderModule(device, vert, nullptr);
    vkDestroyShaderModule(device, frag, nullptr);
}

// ------------------------------------------------------------ events, input

void App::logProfiles() {
    for (const char* hand : {"/user/hand/left", "/user/hand/right"}) {
        XrPath top = XR_NULL_PATH;
        if (XR_FAILED(xrStringToPath(instance, hand, &top))) continue;
        XrInteractionProfileState ps{XR_TYPE_INTERACTION_PROFILE_STATE};
        if (XR_FAILED(xrGetCurrentInteractionProfile(session, top, &ps))) continue;
        char buf[XR_MAX_PATH_LENGTH] = "none";
        uint32_t n = 0;
        if (ps.interactionProfile != XR_NULL_PATH)
            xrPathToString(instance, ps.interactionProfile, sizeof(buf), &n, buf);
        logf("controller %s: %s", hand, buf);
    }
}

void App::pollEvents() {
    XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(instance, &ev) == XR_SUCCESS) {
        if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            auto* e = (XrEventDataSessionStateChanged*)&ev;
            state = e->state;
            logf("session: %s", stateName(state));
            if (state == XR_SESSION_STATE_READY) {
                XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};
                bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                XR(xrBeginSession(session, &bi));
                running = true;
            } else if (state == XR_SESSION_STATE_STOPPING) {
                XR(xrEndSession(session));
                running = false;
            } else if (state == XR_SESSION_STATE_EXITING || state == XR_SESSION_STATE_LOSS_PENDING) {
                g_quit = 2;
            }
        } else if (ev.type == XR_TYPE_EVENT_DATA_DISPLAY_REFRESH_RATE_CHANGED_FB) {
            auto* e = (XrEventDataDisplayRefreshRateChangedFB*)&ev;
            refreshRate = e->toDisplayRefreshRate;
            logf("refresh rate: %.0f Hz -> %.0f Hz", e->fromDisplayRefreshRate, e->toDisplayRefreshRate);
        } else if (ev.type == XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED) {
            logProfiles();
        } else if (ev.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
            g_quit = 2;
        }
        ev = {XR_TYPE_EVENT_DATA_BUFFER};
    }
}

void App::pollActions() {
    if (state != XR_SESSION_STATE_FOCUSED) return;
    XrActiveActionSet active{actionSet, XR_NULL_PATH};
    XrActionsSyncInfo si{XR_TYPE_ACTIONS_SYNC_INFO};
    si.countActiveActionSets = 1;
    si.activeActionSets = &active;
    if (XR_FAILED(xrSyncActions(session, &si))) return;

    auto pressed = [&](XrAction a) {
        XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
        gi.action = a;
        XrActionStateBoolean s{XR_TYPE_ACTION_STATE_BOOLEAN};
        if (XR_FAILED(xrGetActionStateBoolean(session, &gi, &s))) return false;
        return s.isActive && s.changedSinceLastSync && s.currentState;
    };
    bool select = pressed(selectAction);
    bool back = pressed(backAction);

    // The stick counts once per push: it has to come back to the middle first.
    int stick = 0;
    {
        XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
        gi.action = moveAction;
        XrActionStateFloat s{XR_TYPE_ACTION_STATE_FLOAT};
        if (XR_SUCCEEDED(xrGetActionStateFloat(session, &gi, &s)) && s.isActive) {
            int where = s.currentState > 0.6f ? 1 : s.currentState < -0.6f ? -1 : 0;
            bool centred = std::fabs(s.currentState) < 0.3f;
            if (where != 0 && stickLatch == 0) {
                stick = where;
                stickLatch = where;
            } else if (centred) {
                stickLatch = 0;
            }
        }
    }

    if (inMenu) {
        if (stick > 0 || pressed(upAction)) moveMenu(-1);  // stick up = up the list
        if (stick < 0 || pressed(downAction)) moveMenu(+1);
        if (select) {
            menuSince = now();
            activate(kItems[menuIndex]);
        }
    } else {
        if (back) {
            if (opt.direct) g_quit = 1;
            else stopProgram("back to the menu");
        } else if (select) {
            nextPhase(now(), true);
        }
    }
}

// ------------------------------------------------------------ programs

void App::startProgram(Program p, double minutes, const std::string& title) {
    runTitle = title;
    phases.clear();
    switch (p) {
        case Program::Wash:
            for (auto& ph : kWash)
                if (opt.noise || ph.mode != kNoise) phases.push_back(ph);
            break;
        case Program::Noise: phases = kNoiseOnly; break;
        case Program::White: phases = kWhiteOnly; break;
        case Program::Test: phases = kTest; break;
    }
    double t = now();
    inMenu = false;
    phaseIndex = 0;
    phaseStart = runStart = lastReport = t;
    runLimit = std::clamp(minutes, 0.05, kMaxMinutes) * 60.0;
    fadeFrom = lastColor = kBlack;
    logf("start: %s for %.1f minutes, brightness %.0f%%%s", phases[0].name, runLimit / 60.0,
         opt.brightness * 100.0f, (p == Program::Wash && !opt.noise) ? ", no noise" : "");
}

void App::stopProgram(const char* why) {
    logf("stop: %s after %.1f minutes", why, (now() - runStart) / 60.0);
    inMenu = true;
    menuSince = now();
}

void App::nextPhase(double t, bool byUser) {
    fadeFrom = lastColor;
    phaseIndex = (phaseIndex + 1) % phases.size();
    phaseStart = t;
    logf("%s: %s", byUser ? "next" : "pattern", phases[phaseIndex].name);
}

Push App::currentPush(double t) {
    const Phase* ph = &phases[phaseIndex];
    if (t - phaseStart >= ph->seconds) {
        nextPhase(t, false);
        ph = &phases[phaseIndex];
    }
    double local = t - phaseStart;

    // Colours are chosen as display values (what the panel should show), then
    // converted if the swapchain expects linear light.
    Rgb c = ph->color;
    if (ph->mode == kSolid) {
        float k = (float)std::clamp(local / kFadeSeconds, 0.0, 1.0);
        k = k * k * (3.0f - 2.0f * k);
        c = {fadeFrom.r + (c.r - fadeFrom.r) * k, fadeFrom.g + (c.g - fadeFrom.g) * k,
             fadeFrom.b + (c.b - fadeFrom.b) * k};
        lastColor = c;
    } else {
        lastColor = {0.5f, 0.5f, 0.5f};  // what noise and bars average out to
    }

    Push p{};
    p.color[0] = encode(c.r * opt.brightness);
    p.color[1] = encode(c.g * opt.brightness);
    p.color[2] = encode(c.b * opt.brightness);
    p.color[3] = 1.0f;
    p.color2[3] = 1.0f;  // bars: second colour is black
    p.time = (float)local;
    p.mode = ph->mode;
    p.frame = frameCount;
    p.bandPx = 512.0f;
    return p;
}

// ------------------------------------------------------------ menu logic

std::string App::itemLabel(Item it) const {
    char buf[64];
    switch (it) {
        case Item::Wash30: return "Refresh   30 minutes";
        case Item::Wash60: return "Refresh   1 hour";
        case Item::Wash120: return "Refresh   2 hours";
        case Item::Wash240: return "Refresh   4 hours";
        case Item::Test: return "Test fields (look for retention)";
        case Item::White60: return "White only   1 hour";
        case Item::Noise30: return "Noise only (flicker)   30 minutes";
        case Item::Brightness:
            snprintf(buf, sizeof(buf), "Brightness: %d%%", (int)std::lround(opt.brightness * 100.0f));
            return buf;
        case Item::Noise: return opt.noise ? "Noise step: on" : "Noise step: off";
        case Item::Quit: return "Quit";
    }
    return "";
}

void App::activate(Item it) {
    switch (it) {
        case Item::Wash30: startProgram(Program::Wash, 30, "Refresh, 30 minutes"); break;
        case Item::Wash60: startProgram(Program::Wash, 60, "Refresh, 1 hour"); break;
        case Item::Wash120: startProgram(Program::Wash, 120, "Refresh, 2 hours"); break;
        case Item::Wash240: startProgram(Program::Wash, 240, "Refresh, 4 hours"); break;
        case Item::Test: startProgram(Program::Test, 10, "Test fields"); break;
        case Item::White60: startProgram(Program::White, 60, "White only, 1 hour"); break;
        case Item::Noise30: startProgram(Program::Noise, 30, "Noise only, 30 minutes"); break;
        case Item::Brightness:
            opt.brightness = opt.brightness > 0.9f ? 0.75f : opt.brightness > 0.6f ? 0.5f
                             : opt.brightness > 0.4f ? 0.25f : 1.0f;
            break;
        case Item::Noise: opt.noise = !opt.noise; break;
        case Item::Quit: g_quit = 1; break;
    }
}

void App::moveMenu(int delta) {
    menuIndex = (menuIndex + delta + kItemCount) % kItemCount;
    menuSince = now();
}

// ------------------------------------------------------------ drawing

// All drawing of one frame goes into a single command buffer: beginDrawing,
// any number of draw() calls, then finishDrawing, which submits once, waits
// for the GPU and hands the images back to the runtime.
void App::beginDrawing() {
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK(vkBeginCommandBuffer(cmd, &bi));
    acquired.clear();
}

// Acquires the next image of a swapchain and runs `body` inside a render pass
// on it, with the pipeline bound.
void App::draw(Target& target, const std::function<void()>& body) {
    uint32_t index = 0;
    XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    XR(xrAcquireSwapchainImage(target.handle, &ai, &index));
    acquired.push_back(target.handle);
    XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wi.timeout = XR_INFINITE_DURATION;
    XR(xrWaitSwapchainImage(target.handle, &wi));

    VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rbi.renderPass = renderPass;
    rbi.framebuffer = target.framebuffers[index];
    rbi.renderArea = {{0, 0}, {target.width, target.height}};
    vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport viewport{0, 0, (float)target.width, (float)target.height, 0, 1};
    VkRect2D scissor{{0, 0}, {target.width, target.height}};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    body();
    vkCmdEndRenderPass(cmd);
}

void App::finishDrawing() {
    VK(vkEndCommandBuffer(cmd));
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    VK(vkQueueSubmit(queue, 1, &si, fence));
    VK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX));
    VK(vkResetFences(device, 1, &fence));
    for (XrSwapchain sc : acquired) {
        XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        XR(xrReleaseSwapchainImage(sc, &ri));
    }
    acquired.clear();
}

void App::pushSolid(Rgb c) {
    Push p{};
    p.color[0] = encode(c.r);
    p.color[1] = encode(c.g);
    p.color[2] = encode(c.b);
    p.color[3] = 1.0f;
    p.mode = kSolid;
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push), &p);
}

void App::fillRect(const Target& t, int x, int y, int w, int h) {
    int x0 = std::max(x, 0), y0 = std::max(y, 0);
    int x1 = std::min(x + w, (int)t.width), y1 = std::min(y + h, (int)t.height);
    if (x1 <= x0 || y1 <= y0) return;
    VkRect2D scissor{{x0, y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdDraw(cmd, 3, 1, 0, 0);
}

// 8x8 bitmap font, one filled rectangle per horizontal run of lit pixels.
void App::drawText(const Target& t, int x, int y, int scale, const std::string& s) {
    for (unsigned char ch : s) {
        const char* glyph = font8x8_basic[ch < 128 ? ch : '?'];
        for (int row = 0; row < 8; row++) {
            unsigned bits = (unsigned char)glyph[row];
            for (int col = 0; col < 8;) {
                if (!(bits >> col & 1)) {
                    col++;
                    continue;
                }
                int start = col;
                while (col < 8 && (bits >> col & 1)) col++;
                fillRect(t, x + start * scale, y + row * scale, (col - start) * scale, scale);
            }
        }
        x += 8 * scale;
    }
}

void App::drawMenu() {
    const Target& t = menuTarget;
    const Rgb bg{0.06f, 0.07f, 0.09f}, text{0.62f, 0.64f, 0.68f}, dim{0.36f, 0.38f, 0.42f};
    const Rgb accent{0.20f, 0.52f, 0.60f}, onAccent{0.02f, 0.03f, 0.04f};

    pushSolid(bg);
    fillRect(t, 0, 0, t.width, t.height);

    pushSolid(accent);
    drawText(t, 64, 56, 6, "VR PIXEL REFRESHER");
    fillRect(t, 64, 124, 864, 4);

    const int top = 168, lineH = 54, scale = 4;
    for (int i = 0; i < kItemCount; i++) {
        int y = top + i * lineH;
        if (i == menuIndex) {
            pushSolid(accent);
            fillRect(t, 48, y - 12, t.width - 96, lineH - 4);
            pushSolid(onAccent);
        } else {
            pushSolid(text);
        }
        drawText(t, 72, y, scale, itemLabel(kItems[i]));
    }

    pushSolid(dim);
    int y = top + kItemCount * lineH + 28;
    drawText(t, 64, y, 3, "Stick or arrows: move    Trigger or A: select");
    drawText(t, 64, y + 36, 3, "While running:  Trigger = next   B = menu");
    drawText(t, 64, y + 88, 3, "Noise flickers. Avoid it, and turn the step off,");
    drawText(t, 64, y + 124, 3, "if flicker bothers you. No need to wear the headset.");

    int left = (int)std::ceil(kMenuIdleSeconds - (now() - menuSince));
    char buf[64];
    snprintf(buf, sizeof(buf), "Closes by itself in %d:%02d", std::max(left, 0) / 60, std::max(left, 0) % 60);
    drawText(t, 64, (int)t.height - 56, 3, buf);
    drawText(t, (int)t.width - 64 - 8 * 3 * (int)strlen("v" APP_VERSION), (int)t.height - 56, 3, "v" APP_VERSION);
}

void App::drawBanner() {
    const Target& t = menuTarget;
    pushSolid({0.06f, 0.07f, 0.09f});
    fillRect(t, 0, 0, t.width, kBannerH);
    pushSolid({0.62f, 0.64f, 0.68f});
    drawText(t, 48, 32, 5, runTitle);
    pushSolid({0.36f, 0.38f, 0.42f});
    drawText(t, 48, 104, 3, phases.size() > 1 ? "Trigger or A: next pattern      B: back"
                                             : "B: back");
}

// ------------------------------------------------------------ frame loop

void App::frame() {
    XrFrameState fs{XR_TYPE_FRAME_STATE};
    XrFrameWaitInfo fwi{XR_TYPE_FRAME_WAIT_INFO};
    XR(xrWaitFrame(session, &fwi, &fs));
    XrFrameBeginInfo fbi{XR_TYPE_FRAME_BEGIN_INFO};
    XR(xrBeginFrame(session, &fbi));

    std::vector<XrCompositionLayerProjectionView> projViews;
    XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
    const XrCompositionLayerBaseHeader* layers[2] = {};
    uint32_t layerCount = 0;

    if (fs.shouldRender) {
        std::vector<XrView> views(eyes.size(), {XR_TYPE_VIEW});
        XrViewState vs{XR_TYPE_VIEW_STATE};
        XrViewLocateInfo li{XR_TYPE_VIEW_LOCATE_INFO};
        li.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        li.displayTime = fs.predictedDisplayTime;
        li.space = viewSpace;
        uint32_t n = 0;
        XR(xrLocateViews(session, &li, &vs, (uint32_t)views.size(), &n, views.data()));

        Push push{};
        if (inMenu) {
            push.color[3] = 1.0f;  // black behind the menu
            push.mode = kSolid;
        } else {
            push = currentPush(now());
        }

        beginDrawing();
        projViews.resize(n, {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW});
        for (uint32_t i = 0; i < n; i++) {
            draw(eyes[i], [&] {
                vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push), &push);
                vkCmdDraw(cmd, 3, 1, 0, 0);
            });
            projViews[i].pose = views[i].pose;
            if (!(vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT)) projViews[i].pose.orientation.w = 1.0f;
            projViews[i].fov = views[i].fov;
            projViews[i].subImage.swapchain = eyes[i].handle;
            projViews[i].subImage.imageRect = {{0, 0}, {(int32_t)eyes[i].width, (int32_t)eyes[i].height}};
        }
        layer.space = viewSpace;
        layer.viewCount = n;
        layer.views = projViews.data();
        layers[layerCount++] = (const XrCompositionLayerBaseHeader*)&layer;

        bool banner = !inMenu && now() - runStart < kBannerSeconds;
        if (inMenu || banner) {
            // The banner uses only the top strip of the menu's image.
            uint32_t h = inMenu ? menuTarget.height : kBannerH;
            float width = inMenu ? 1.4f : 1.0f;
            draw(menuTarget, [&] {
                if (inMenu) drawMenu();
                else drawBanner();
            });
            quad.space = localSpace;
            quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            quad.subImage.swapchain = menuTarget.handle;
            quad.subImage.imageRect = {{0, 0}, {(int32_t)menuTarget.width, (int32_t)h}};
            quad.pose.orientation.w = 1.0f;
            quad.pose.position = {0.0f, inMenu ? 0.0f : -0.25f, -1.6f};
            quad.size = {width, width * (float)h / (float)menuTarget.width};
            layers[layerCount++] = (const XrCompositionLayerBaseHeader*)&quad;
        }
        finishDrawing();
        frameCount++;
        double t = now();
        if (firstFrameAt < 0) firstFrameAt = t;
        renderSeconds = t - firstFrameAt;
    }

    XrFrameEndInfo fei{XR_TYPE_FRAME_END_INFO};
    fei.displayTime = fs.predictedDisplayTime;
    fei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    fei.layerCount = layerCount;
    fei.layers = layers;
    XR(xrEndFrame(session, &fei));
}

void App::run() {
    menuSince = now();
    if (opt.direct) startProgram(opt.program, opt.minutes, "Pixel refresh");
    else logf("menu open (closes by itself after %.0f idle seconds)", kMenuIdleSeconds);

    double exitAsked = 0;
    while (g_quit != 2) {
        pollEvents();
        if (g_quit == 2) break;
        double t = now();

        if (!inMenu && t - runStart >= runLimit) {
            if (opt.direct) g_quit = 1;
            stopProgram("time is up");
        }
        if (inMenu && !opt.direct && g_quit == 0 && t - menuSince >= kMenuIdleSeconds) {
            logf("menu left alone, closing");
            g_quit = 1;
        }
        if (g_quit == 1 && !exitRequested) {
            exitRequested = true;
            exitAsked = t;
            if (!running) break;
            XR(xrRequestExitSession(session));
        }

        if (running) {
            pollActions();
            frame();
            if (!inMenu && t - lastReport >= 60.0) {
                lastReport = t;
                logf("%.0f of %.0f minutes (%s)", (t - runStart) / 60.0, runLimit / 60.0, stateName(state));
            }
        } else {
            if (exitRequested && t - exitAsked > 10.0) break;  // the runtime never answered
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
    logf("done: %d frames in %.1f minutes, %.1f frames per second", frameCount, now() / 60.0,
         renderSeconds > 0 ? (frameCount - 1) / renderSeconds : 0.0);
}

void App::destroy() {
    if (device) vkDeviceWaitIdle(device);
    auto destroyTarget = [&](Target& t) {
        for (auto fb : t.framebuffers) vkDestroyFramebuffer(device, fb, nullptr);
        for (auto v : t.views) vkDestroyImageView(device, v, nullptr);
        if (t.handle) xrDestroySwapchain(t.handle);
    };
    for (auto& eye : eyes) destroyTarget(eye);
    destroyTarget(menuTarget);
    if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
    if (layout) vkDestroyPipelineLayout(device, layout, nullptr);
    if (renderPass) vkDestroyRenderPass(device, renderPass, nullptr);
    if (viewSpace) xrDestroySpace(viewSpace);
    if (localSpace) xrDestroySpace(localSpace);
    if (session) xrDestroySession(session);
    if (fence) vkDestroyFence(device, fence, nullptr);
    if (pool) vkDestroyCommandPool(device, pool, nullptr);
    if (device) vkDestroyDevice(device, nullptr);
    if (vkInstance) vkDestroyInstance(vkInstance, nullptr);
    if (instance) xrDestroyInstance(instance);
    g_instance = XR_NULL_HANDLE;
}

int main(int argc, char** argv) {
    App app;
    int code = 0;
    try {
        app.opt = parseArgs(argc, argv);
        signal(SIGINT, onSignal);
        signal(SIGTERM, onSignal);

        app.createInstance();
        if (app.opt.probe) {
            app.probe();
        } else {
            app.createVulkan();
            app.createActions();
            app.createSession();
            app.createSwapchains();
            app.createPipeline();
            app.run();
        }
    } catch (const std::exception& e) {
        fprintf(stderr, "error: %s\n", e.what());
        code = 1;
    }
    app.destroy();
    return code;
}
