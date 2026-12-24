const path = require("path");
const url = require("url");
const { app, BrowserWindow, ipcMain, dialog, shell, protocol, net } = require("electron");
const { watchParent } = require("./backendWatch");
const ALLOWED_EXTERNAL_PROTOCOLS = ["https:", "http:"];

/* Keys that zoom the page when Ctrl or Cmd is held. See the before-input-event
   handler in createWindow for why this app has no zoom. */
const ZOOM_KEYS = ["+", "-", "=", "_", "0"];

/**
 * The scheme the built bundle is served under.
 *
 * Not file:. Vite emits the entry as <script type="module">, module scripts are
 * fetched under CORS rules, and a file:// page has the opaque origin "null" --
 * so Chromium blocked every script and stylesheet in the bundle and the window
 * came up white. Nothing in the build was wrong; the scheme was.
 *
 * `standard` is what makes app://bundle/assets/x.js resolve the way a URL is
 * expected to (a host, then a path), which is what the relative hrefs in
 * index.html need. `secure` puts the page in a secure context, so the web APIs
 * that require one -- navigator.clipboard, crypto.subtle -- are available where
 * over file:// they were simply absent.
 *
 * A standard scheme reads the first segment as the host, so index.html has to
 * be addressed under one; hence the fixed "bundle" host below.
 */
const APP_SCHEME = "app";
const APP_HOST = "bundle";

/* FD-8431: ELECTRON_START_URL is how `npm run electron-dev` points the window at
   the Vite dev server. A packaged build ignores it: otherwise anyone who could
   set the environment of the elevated Toolkit would choose the page this window
   shows, with this preload. */
const DEV_START_URL = app.isPackaged ? undefined : process.env.ELECTRON_START_URL;
const START_URL = DEV_START_URL || `${APP_SCHEME}://${APP_HOST}/index.html`;

/** Whether `target` is a page of this app: the bundle, or the dev server in development. */
function isAppUrl(target) {
	try {
		const parsed = new URL(target);
		if (parsed.protocol === `${APP_SCHEME}:` && parsed.host === APP_HOST) return true;
		return DEV_START_URL !== undefined && parsed.origin === new URL(DEV_START_URL).origin;
	} catch {
		return false;
	}
}

/** Hand an http(s) link to the user's browser; anything else is dropped. */
function openOutside(target) {
	try {
		if (ALLOWED_EXTERNAL_PROTOCOLS.includes(new URL(target).protocol)) {
			// A browser that fails to start rejects the promise: drop it, as the
			// "openExternal" IPC handler does, rather than leave it unhandled.
			shell.openExternal(target).catch(() => {});
		}
	} catch {
		// invalid URL — silently ignore
	}
}

protocol.registerSchemesAsPrivileged([
	{
		scheme: APP_SCHEME,
		privileges: { standard: true, secure: true, supportFetchAPI: true },
	},
]);

/** Where the built bundle sits, reached from either public/ or build/. */
const bundleRoot = () => path.join(__dirname, "..", "build");

/** Serve the bundle, refusing anything that resolves outside it. */
function registerBundleProtocol() {
	protocol.handle(APP_SCHEME, (request) => {
		const root = bundleRoot();
		const { pathname } = new URL(request.url);
		const relative = pathname === "/" ? "index.html" : decodeURIComponent(pathname).slice(1);
		const filePath = path.resolve(root, relative);

		/* A request is only ever for something we shipped; ".." in the path is
		   not a route we have, it is someone reading the disk. */
		if (filePath !== root && !filePath.startsWith(root + path.sep)) {
			return new Response("Forbidden", { status: 403 });
		}

		/* net.fetch rather than fs: it reads out of the asar the packaged app
		   runs from, and answers with the right Content-Type. */
		return net.fetch(url.pathToFileURL(filePath).toString());
	});
}
// Keep a global reference of the window object, if you don't, the window will
// be closed automatically when the JavaScript object is garbage collected.

const gotTheLock = app.requestSingleInstanceLock();

if (!gotTheLock) {
	app.quit();
} else {
	app.on("second-instance", (event, commandLine, workingDirectory) => {
		// Print out data received from the second instance.
		// console.log(additionalData)

		// Someone tried to run a second instance, we should focus our window.
		if (mainWindow) {
			if (mainWindow.isMinimized()) mainWindow.restore();
			mainWindow.focus();
		}
	});
}

// FD-7330: the C++ backend now binds to a random free port each launch
// (instead of a fixed 8081) and passes it here as --api-port=<port>. Falls
// back to 8081 -- the old fixed port -- if missing (e.g. launched directly
// for local dev without the backend spawning it).
function getApiPort() {
	const arg = process.argv.find((a) => a.startsWith("--api-port="));
	const port = arg ? parseInt(arg.split("=")[1], 10) : NaN;
	return Number.isInteger(port) && port > 0 ? port : 8081;
}
const apiPort = getApiPort();

/* FD-8633: whether the Toolkit that started this window has stopped (see backendWatch.js). Watched only when the
   Toolkit started it, which passes --api-port: launched any other way (local development) the parent is not it. */
let backendStopped = false;
const startedByToolkit = process.argv.some((a) => a.startsWith("--api-port="));

let mainWindow;
function createWindow() {
	// Create the browser window. it will create a rendered process
	mainWindow = new BrowserWindow({
		autoHideMenuBar: true,
		title: "Drive Media",
		// Electron paints a white window until the renderer's first frame, which on this app is
		// after the bundle has parsed and React has mounted -- long enough to read as a fault.
		// The colour matches the app's own background so the two are indistinguishable, and the
		// window is held back until there is something in it.
		backgroundColor: "#111F42",
		show: false,
		width: 1480,
		height: 768,
		maximizable: false, // not support on linux
		fullscreenable: false,
		webPreferences: {
			preload: path.join(__dirname, "preload.js"),
			contextIsolation: true,
			nodeIntegration: false,
			// FD-8431: the renderer runs in Chromium's sandbox. preload.js needs
			// only contextBridge, ipcRenderer and process.argv, all of which a
			// sandboxed preload has.
			sandbox: true,
			webviewTag: false,
			devTools: false,
			// FD-7330: relays apiPort into preload.js's own process.argv (preload
			// runs in a separate context from this main process, so it can't just
			// read the argv above directly).
			additionalArguments: [`--api-port=${apiPort}`],
		},
		frame: false, // this will disable title bar,
		icon: path.join(__dirname, "src", "assets", "icons", "OPSWAT.ico"),
	});

	mainWindow.once("ready-to-show", () => {
		mainWindow.show();
	});

	/* FD-8431: the "read-file" handler is gone. preload.js never exposed it, and
	   it read any file the elevated Toolkit can for whoever reached ipcRenderer. */

	ipcMain.handle("openExternal", async (_event, url) => {
		try {
			const parsed = new URL(url);
			if (ALLOWED_EXTERNAL_PROTOCOLS.includes(parsed.protocol)) {
				await shell.openExternal(url);
			}
		} catch {
			// invalid URL — silently ignore
		}
	});

	ipcMain.handle("openFolderDialog", async (event) => {
		const result = await dialog.showOpenDialog(mainWindow, {
			properties: ["openDirectory"],
		});
		return result.filePaths.length > 0 ? result.filePaths[0] : null;
	});
	mainWindow.setResizable(false);
	// and load the index.html of the app.
	/* FD-8431: the window only ever shows this app. A link or a script that
	   tries to take it elsewhere is stopped, and an http(s) target goes to the
	   user's browser instead; no second window is ever opened. */
	mainWindow.webContents.on("will-navigate", (event, target) => {
		if (!isAppUrl(target)) {
			event.preventDefault();
			openOutside(target);
		}
	});
	mainWindow.webContents.on("will-redirect", (event, target) => {
		if (!isAppUrl(target)) {
			event.preventDefault();
		}
	});
	mainWindow.webContents.setWindowOpenHandler(({ url: target }) => {
		openOutside(target);
		return { action: "deny" };
	});
	mainWindow.webContents.on("will-attach-webview", (event) => {
		event.preventDefault();
	});

	mainWindow.loadURL(START_URL);
	if (process.env.NODE_ENV === "development") {
		mainWindow.webContents.openDevTools();
	}
	// Emitted when the window is closed.
	mainWindow.on("closed", function () {
		mainWindow = null;
	});

	mainWindow.webContents.on("before-input-event", (event, input) => {
		const isReload = (input.control || input.meta) && input.key.toLowerCase() === "r";
		const isF5 = input.key === "F5";
		/* FD-7729: the window is a fixed 1480x768 and cannot be resized, so every
		   panel is laid out against exactly one geometry -- the scan report's
		   Section Information among them, which has to fit the space the summary
		   above it leaves, with no scrollbar to fall back on. Zooming rescales
		   that layout without resizing the window, which puts the last row
		   (Host Name, MD Drive Version, MAC, Memory) straight back off the
		   bottom. There is no layout at any level but 1, so zoom is not offered.

		   ZOOM_KEYS carries the shifted and numpad spellings too: Ctrl+Shift+=
		   arrives as "+" rather than "=", Ctrl+Shift+- as "_", and the numpad
		   keys as "+" and "-". */
		const isZoom = (input.control || input.meta) && ZOOM_KEYS.includes(input.key);

		if (isReload || isF5 || isZoom) {
			event.preventDefault(); // Block Ctrl+R, Cmd+R, F5, and zoom
		}
	});

	/* Ctrl+wheel and pinch-to-zoom never pass through before-input-event, and
	   neither would a menu accelerator, so the factor is pinned as well as the
	   keys blocked: whatever moves it, it goes straight back to 1. Chromium
	   also persists zoom per origin, and the bundle now loads from one fixed
	   app:// origin -- without this a single stray zoom would survive restarts
	   and leave the report clipped for good. */
	mainWindow.webContents.on("zoom-changed", (event) => {
		event.sender.setZoomFactor(1);
	});
	mainWindow.webContents.on("did-finish-load", () => {
		mainWindow.webContents.setZoomFactor(1);
		mainWindow.webContents.setVisualZoomLevelLimits(1, 1);
	});

	// when hit minimize from front-end
	ipcMain.on("minimize", (event, arg) => {
		console.log("receive message minimize from fe");
		mainWindow.minimize();
	});
}
// Disable GPU acceleration entirely — avoids "Failed to create shared context for
// virtualization" GPU errors on RDP/VDI/headless-GPU machines. Must be called
// before app 'ready'.
app.disableHardwareAcceleration();
/* FD-8431: no more "no-sandbox", which took every process out of Chromium's
   sandbox. It went in for the GPU process ("InitializeSandbox() called with
   multiple threads in process gpu-process"), so that one stays unsandboxed; the
   renderer that shows the pages is sandboxed. */
app.commandLine.appendSwitch("disable-gpu-sandbox");
app.enableSandbox();

// QA-only: expose Chrome DevTools Protocol so the DTK automation framework
// (Playwright) can attach. build-config.json is rewritten by TeamCity's QA
// builder; production builds ship the default {qaBuild: false} and stay closed.
try {
	const buildConfig = require("./build-config.json");
	if (buildConfig && buildConfig.qaBuild === true) {
		const cdpPort = String(buildConfig.cdpPort || 9222);
		app.commandLine.appendSwitch("remote-debugging-port", cdpPort);
		app.commandLine.appendSwitch("remote-debugging-address", "127.0.0.1");
	}
} catch (_) {
	// missing/invalid build-config.json → treat as non-QA build, port stays closed
}

app.on("ready", () => {
	/* Has to be inside ready: protocol.handle needs the session, and the scheme
	   it serves was declared at the top of this file, which is the half that
	   has to happen before ready. */
	registerBundleProtocol();
	createWindow();
	if (startedByToolkit) {
		watchParent({
			pid: process.ppid,
			onGone: () => {
				backendStopped = true;
				if (mainWindow && !mainWindow.isDestroyed()) mainWindow.webContents.send("backendStopped");
			},
		});
	}
});
// Quit when all windows are closed.
app.on("window-all-closed", function () {
	// On OS X it is common for applications and their menu bar
	// to stay active until the user quits explicitly with Cmd + Q
	if (process.platform !== "darwin") {
		app.quit();
	}
});
app.on("activate", function () {
	if (mainWindow === null) {
		createWindow();
	}
});

// FD-8633: a page that starts listening after the Toolkit stopped still learns it.
ipcMain.handle("isBackendStopped", () => backendStopped);

ipcMain.on("closed", (event, arg) => {
	console.log("receive message closed from fe");
	// clearInterval(timer);
	app.quit();
});
