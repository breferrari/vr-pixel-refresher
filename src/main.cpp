// vr-pixel-refresher: fills both eyes of a VR headset, edge to edge, with
// slowly changing full-field colour, noise and moving bars. Meant to help
// temporary image retention on LCD panels fade, and to give uniform test
// fields for checking whether retention is there at all.
//
// OpenXR + Vulkan, no window. One full-screen triangle per eye.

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
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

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

static volatile std::sig_atomic_t g_quit = 0;
static void onSignal(int) { g_quit = 1; }

// ---------------------------------------------------------------- options

enum class Program { Wash, Noise, White, Test };

struct Options {
    Program program = Program::Wash;
    double minutes = 30.0;
    float brightness = 1.0f;
    bool probe = false;
    bool minutesSet = false;
};

static void usage() {
    puts("vr-pixel-refresher " APP_VERSION "\n"
         "\n"
         "Usage: vr-pixel-refresher [--mode wash|noise|white|test] [--minutes N]\n"
         "                        [--brightness 0.1-1.0] [--probe]\n"
         "\n"
         "Modes\n"
         "  wash   (default) mostly white, with black, colours, noise and bars mixed in\n"
         "  noise  random on/off subpixels only\n"
         "  white  plain white field\n"
         "  test   uniform fields for spotting retention; trigger steps to the next one\n"
         "\n"
         "Options\n"
         "  --minutes N      stop after N minutes (default 30; 10 in test mode; max 1440)\n"
         "  --brightness X   scale the output, 0.1 to 1.0 (default 1.0)\n"
         "  --probe          print what the OpenXR runtime reports and exit (shows nothing)\n"
         "\n"
         "Controls: trigger / A = next, menu / B = quit. Ctrl+C in the terminal also quits.\n"
         "\n"
         "Warning: 'noise' flickers at pixel level. Do not use it, or look at it, if you\n"
         "are sensitive to flicker. The headset does not need to be on your head.");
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
        } else if (a == "--probe") {
            o.probe = true;
        } else if (a == "--mode") {
            std::string m = value();
            if (m == "wash") o.program = Program::Wash;
            else if (m == "noise") o.program = Program::Noise;
            else if (m == "white") o.program = Program::White;
            else if (m == "test") o.program = Program::Test;
            else fail("unknown mode: " + m);
        } else if (a == "--minutes") {
            o.minutes = std::clamp(atof(value().c_str()), 0.05, 1440.0);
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

static const Rgb kBlack{0, 0, 0}, kWhite{1, 1, 1};

// Weighted towards plain white, which is what display makers recommend for
// LCD image persistence (white, or white alternating with black). The noise,
// bars and primaries add variety; the grey at the end is for checking progress.
static const std::vector<Phase> kWash = {
    {"white", kSolid, {1, 1, 1}, 90}, {"black", kSolid, {0, 0, 0}, 10},
    {"white", kSolid, {1, 1, 1}, 90}, {"red", kSolid, {1, 0, 0}, 10},
    {"green", kSolid, {0, 1, 0}, 10}, {"blue", kSolid, {0, 0, 1}, 10},
    {"noise", kNoise, {1, 1, 1}, 20}, {"bars", kBars, {1, 1, 1}, 20},
    {"white", kSolid, {1, 1, 1}, 90}, {"grey", kSolid, {0.5f, 0.5f, 0.5f}, 10},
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

static const double kFadeSeconds = 3.0;  // solid colours fade in, never snap

static float srgbToLinear(float v) {
    return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

// ---------------------------------------------------------------- app

struct EyeSwapchain {
    XrSwapchain handle = XR_NULL_HANDLE;
    uint32_t width = 0, height = 0;
    std::vector<VkImage> images;
    std::vector<VkImageView> views;
    std::vector<VkFramebuffer> framebuffers;
};

struct App {
    Options opt;

    XrInstance instance = XR_NULL_HANDLE;
    XrSystemId systemId = XR_NULL_SYSTEM_ID;
    XrSession session = XR_NULL_HANDLE;
    XrSpace viewSpace = XR_NULL_HANDLE;
    XrSessionState state = XR_SESSION_STATE_UNKNOWN;
    bool running = false;
    bool exitRequested = false;

    XrActionSet actionSet = XR_NULL_HANDLE;
    XrAction nextAction = XR_NULL_HANDLE, quitAction = XR_NULL_HANDLE;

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
    std::vector<EyeSwapchain> eyes;

    // pattern state
    const std::vector<Phase>* phases = &kWash;
    size_t phaseIndex = 0;
    double phaseStart = 0;  // seconds on the app clock
    Rgb fadeFrom = kBlack;
    Rgb lastColor = kBlack;
    int32_t frameCount = 0;
    std::chrono::steady_clock::time_point t0;

    double now() const {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    }

    void createInstance();
    void probe();
    void createVulkan();
    void createSession();
    void createActions();
    void createSwapchains();
    void createPipeline();
    void pollEvents();
    void pollActions();
    void nextPhase(double t, bool byUser);
    Push currentPush(double t);
    void renderEye(EyeSwapchain& eye, const Push& push);
    void frame();
    void run();
    void destroy();
};

void App::createInstance() {
    uint32_t n = 0;
    XR(xrEnumerateInstanceExtensionProperties(nullptr, 0, &n, nullptr));
    std::vector<XrExtensionProperties> exts(n, {XR_TYPE_EXTENSION_PROPERTIES});
    XR(xrEnumerateInstanceExtensionProperties(nullptr, n, &n, exts.data()));
    bool hasVulkan2 = false;
    for (auto& e : exts)
        if (!strcmp(e.extensionName, XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME)) hasVulkan2 = true;
    if (!hasVulkan2) fail("the OpenXR runtime does not offer " XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME);

    const char* enabled[] = {XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME};
    XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
    strncpy(ci.applicationInfo.applicationName, "vr-pixel-refresher", XR_MAX_APPLICATION_NAME_SIZE - 1);
    ci.applicationInfo.applicationVersion = 1;
    ci.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    ci.enabledExtensionCount = 1;
    ci.enabledExtensionNames = enabled;
    XrResult r = xrCreateInstance(&ci, &instance);
    if (XR_FAILED(r)) fail("xrCreateInstance failed (" + std::to_string(r) + "). Is the VR runtime running?");
    g_instance = instance;

#define LOAD(fn) XR(xrGetInstanceProcAddr(instance, #fn, (PFN_xrVoidFunction*)&fn))
    LOAD(xrGetVulkanGraphicsRequirements2KHR);
    LOAD(xrCreateVulkanInstanceKHR);
    LOAD(xrGetVulkanGraphicsDevice2KHR);
    LOAD(xrCreateVulkanDeviceKHR);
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
    strcpy(asci.localizedActionSetName, "Pixel refresh");
    XR(xrCreateActionSet(instance, &asci, &actionSet));

    auto makeAction = [&](const char* name, const char* label, XrAction* out) {
        XrActionCreateInfo aci{XR_TYPE_ACTION_CREATE_INFO};
        aci.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
        strcpy(aci.actionName, name);
        strcpy(aci.localizedActionName, label);
        XR(xrCreateAction(actionSet, &aci, out));
    };
    makeAction("next", "Next pattern", &nextAction);
    makeAction("quit", "Quit", &quitAction);

    auto path = [&](const char* s) {
        XrPath p = XR_NULL_PATH;
        XR(xrStringToPath(instance, s, &p));
        return p;
    };
    struct Binding {
        const char* profile;
        std::vector<const char*> next, quit;
    };
    const std::vector<Binding> bindings = {
        {"/interaction_profiles/khr/simple_controller",
         {"/user/hand/left/input/select/click", "/user/hand/right/input/select/click"},
         {"/user/hand/left/input/menu/click", "/user/hand/right/input/menu/click"}},
        {"/interaction_profiles/valve/index_controller",
         {"/user/hand/left/input/trigger/click", "/user/hand/right/input/trigger/click",
          "/user/hand/left/input/a/click", "/user/hand/right/input/a/click"},
         {"/user/hand/left/input/b/click", "/user/hand/right/input/b/click"}},
        {"/interaction_profiles/oculus/touch_controller",
         {"/user/hand/left/input/trigger/value", "/user/hand/right/input/trigger/value",
          "/user/hand/right/input/a/click", "/user/hand/left/input/x/click"},
         {"/user/hand/right/input/b/click", "/user/hand/left/input/y/click", "/user/hand/left/input/menu/click"}},
    };
    for (auto& b : bindings) {
        std::vector<XrActionSuggestedBinding> list;
        for (auto p : b.next) list.push_back({nextAction, path(p)});
        for (auto p : b.quit) list.push_back({quitAction, path(p)});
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

    // Head-locked space: the image is glued to the display, so the compositor
    // has nothing to reproject and no black edges appear when the head moves.
    XrReferenceSpaceCreateInfo rsci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    rsci.poseInReferenceSpace.orientation.w = 1.0f;
    XR(xrCreateReferenceSpace(session, &rsci, &viewSpace));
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
    att.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;  // the triangle covers every pixel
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

    eyes.resize(viewConfigs.size());
    for (size_t i = 0; i < eyes.size(); i++) {
        EyeSwapchain& eye = eyes[i];
        eye.width = viewConfigs[i].recommendedImageRectWidth;
        eye.height = viewConfigs[i].recommendedImageRectHeight;

        XrSwapchainCreateInfo sci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        sci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        sci.format = format;
        sci.sampleCount = 1;
        sci.width = eye.width;
        sci.height = eye.height;
        sci.faceCount = 1;
        sci.arraySize = 1;
        sci.mipCount = 1;
        XR(xrCreateSwapchain(session, &sci, &eye.handle));

        XR(xrEnumerateSwapchainImages(eye.handle, 0, &n, nullptr));
        std::vector<XrSwapchainImageVulkan2KHR> imgs(n, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR});
        XR(xrEnumerateSwapchainImages(eye.handle, n, &n, (XrSwapchainImageBaseHeader*)imgs.data()));

        for (auto& img : imgs) {
            eye.images.push_back(img.image);
            VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            ivci.image = img.image;
            ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            ivci.format = format;
            ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VkImageView view;
            VK(vkCreateImageView(device, &ivci, nullptr, &view));
            eye.views.push_back(view);

            VkFramebufferCreateInfo fbci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fbci.renderPass = renderPass;
            fbci.attachmentCount = 1;
            fbci.pAttachments = &view;
            fbci.width = eye.width;
            fbci.height = eye.height;
            fbci.layers = 1;
            VkFramebuffer fb;
            VK(vkCreateFramebuffer(device, &fbci, nullptr, &fb));
            eye.framebuffers.push_back(fb);
        }
        logf("eye %zu: swapchain %ux%u, %zu images", i, eye.width, eye.height, eye.images.size());
    }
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

void App::pollEvents() {
    XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(instance, &ev) == XR_SUCCESS) {
        if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            auto* e = (XrEventDataSessionStateChanged*)&ev;
            state = e->state;
            if (state == XR_SESSION_STATE_READY) {
                XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};
                bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                XR(xrBeginSession(session, &bi));
                running = true;
                logf("session started");
            } else if (state == XR_SESSION_STATE_STOPPING) {
                XR(xrEndSession(session));
                running = false;
                logf("session stopped");
            } else if (state == XR_SESSION_STATE_EXITING || state == XR_SESSION_STATE_LOSS_PENDING) {
                g_quit = 2;
            }
        } else if (ev.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
            g_quit = 2;
        }
        ev = {XR_TYPE_EVENT_DATA_BUFFER};
    }
}

void App::nextPhase(double t, bool byUser) {
    fadeFrom = lastColor;
    phaseIndex = (phaseIndex + 1) % phases->size();
    phaseStart = t;
    logf("%s: %s", byUser ? "next" : "pattern", (*phases)[phaseIndex].name);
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
    if (pressed(quitAction)) g_quit = 1;
    if (pressed(nextAction)) nextPhase(now(), true);
}

Push App::currentPush(double t) {
    const Phase* ph = &(*phases)[phaseIndex];
    if (t - phaseStart >= ph->seconds) {
        nextPhase(t, false);
        ph = &(*phases)[phaseIndex];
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

    auto encode = [&](float v) {
        v *= opt.brightness;
        return srgbFormat ? srgbToLinear(v) : v;
    };
    Push p{};
    p.color[0] = encode(c.r);
    p.color[1] = encode(c.g);
    p.color[2] = encode(c.b);
    p.color[3] = 1.0f;
    p.color2[3] = 1.0f;  // bars: second colour is black
    p.time = (float)local;
    p.mode = ph->mode;
    p.frame = frameCount;
    p.bandPx = 512.0f;
    return p;
}

void App::renderEye(EyeSwapchain& eye, const Push& push) {
    uint32_t index = 0;
    XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    XR(xrAcquireSwapchainImage(eye.handle, &ai, &index));
    XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wi.timeout = XR_INFINITE_DURATION;
    XR(xrWaitSwapchainImage(eye.handle, &wi));

    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK(vkBeginCommandBuffer(cmd, &bi));
    VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rbi.renderPass = renderPass;
    rbi.framebuffer = eye.framebuffers[index];
    rbi.renderArea = {{0, 0}, {eye.width, eye.height}};
    vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport viewport{0, 0, (float)eye.width, (float)eye.height, 0, 1};
    VkRect2D scissor{{0, 0}, {eye.width, eye.height}};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push), &push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd);
    VK(vkEndCommandBuffer(cmd));

    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    VK(vkQueueSubmit(queue, 1, &si, fence));
    VK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX));
    VK(vkResetFences(device, 1, &fence));

    XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    XR(xrReleaseSwapchainImage(eye.handle, &ri));
}

void App::frame() {
    XrFrameState fs{XR_TYPE_FRAME_STATE};
    XrFrameWaitInfo fwi{XR_TYPE_FRAME_WAIT_INFO};
    XR(xrWaitFrame(session, &fwi, &fs));
    XrFrameBeginInfo fbi{XR_TYPE_FRAME_BEGIN_INFO};
    XR(xrBeginFrame(session, &fbi));

    std::vector<XrCompositionLayerProjectionView> projViews;
    XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    const XrCompositionLayerBaseHeader* layers[1] = {};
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

        Push push = currentPush(now());
        projViews.resize(n, {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW});
        for (uint32_t i = 0; i < n; i++) {
            renderEye(eyes[i], push);
            projViews[i].pose = views[i].pose;
            if (!(vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT)) projViews[i].pose.orientation.w = 1.0f;
            projViews[i].fov = views[i].fov;
            projViews[i].subImage.swapchain = eyes[i].handle;
            projViews[i].subImage.imageRect = {{0, 0}, {(int32_t)eyes[i].width, (int32_t)eyes[i].height}};
        }
        layer.space = viewSpace;
        layer.viewCount = n;
        layer.views = projViews.data();
        layers[0] = (const XrCompositionLayerBaseHeader*)&layer;
        layerCount = 1;
        frameCount++;
    }

    XrFrameEndInfo fei{XR_TYPE_FRAME_END_INFO};
    fei.displayTime = fs.predictedDisplayTime;
    fei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    fei.layerCount = layerCount;
    fei.layers = layers;
    XR(xrEndFrame(session, &fei));
}

void App::run() {
    switch (opt.program) {
        case Program::Wash: phases = &kWash; break;
        case Program::Noise: phases = &kNoiseOnly; break;
        case Program::White: phases = &kWhiteOnly; break;
        case Program::Test: phases = &kTest; break;
    }
    t0 = std::chrono::steady_clock::now();
    phaseStart = 0;
    const double limit = opt.minutes * 60.0;
    double lastReport = 0;
    logf("pattern: %s (stops by itself after %.1f minutes)", (*phases)[0].name, opt.minutes);

    while (g_quit != 2) {
        pollEvents();
        if (g_quit == 2) break;

        double t = now();
        if ((g_quit == 1 || t >= limit) && !exitRequested) {
            logf(g_quit == 1 ? "quit requested" : "time is up");
            exitRequested = true;
            if (running) {
                XR(xrRequestExitSession(session));
            } else {
                break;
            }
        }
        if (running) {
            pollActions();
            frame();
            if (t - lastReport >= 60.0) {
                lastReport = t;
                logf("%.0f of %.0f minutes, %d frames", t / 60.0, opt.minutes, frameCount);
            }
        } else {
            if (exitRequested && t > limit + 10.0) break;  // runtime never answered
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
    logf("done: %d frames in %.1f minutes", frameCount, now() / 60.0);
}

void App::destroy() {
    if (device) vkDeviceWaitIdle(device);
    for (auto& eye : eyes) {
        for (auto fb : eye.framebuffers) vkDestroyFramebuffer(device, fb, nullptr);
        for (auto v : eye.views) vkDestroyImageView(device, v, nullptr);
        if (eye.handle) xrDestroySwapchain(eye.handle);
    }
    if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
    if (layout) vkDestroyPipelineLayout(device, layout, nullptr);
    if (renderPass) vkDestroyRenderPass(device, renderPass, nullptr);
    if (viewSpace) xrDestroySpace(viewSpace);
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
