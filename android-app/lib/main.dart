// SW Pad for Android: finds SW Pad on the PC over Wi-Fi, pairs with the 6-digit code from
// SW Pad's tray menu, then shows the pad full screen. If the PC gets a new address (or SW
// Pad a new port) the app finds it again by itself, like the ESP32 displays do.
import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:shared_preferences/shared_preferences.dart';
import 'package:wakelock_plus/wakelock_plus.dart';
import 'package:webview_flutter/webview_flutter.dart';

const discoveryPort = 8766; // SW Pad answers "SWPAD?" here with "SWPAD <port> <PC name>"
const bg = Color(0xFF0E0F12);
const panel = Color(0xFF1A1C22);
const accent = Color(0xFF3D8BFD);

void main() {
  WidgetsFlutterBinding.ensureInitialized();
  runApp(const SwPadApp());
}

class FoundPc {
  final String ip;
  final int port;
  final String name;
  FoundPc(this.ip, this.port, this.name);
}

/// Saved pairing: where SW Pad was last seen, and its token.
class Pairing {
  String ip;
  int port;
  String token;
  String name;
  Pairing(this.ip, this.port, this.token, this.name);

  String get base => 'http://$ip:$port';

  static Future<Pairing?> load() async {
    final p = await SharedPreferences.getInstance();
    final t = p.getString('token');
    final ip = p.getString('ip');
    if (t == null || ip == null) return null;
    return Pairing(ip, p.getInt('port') ?? 8767, t, p.getString('name') ?? 'PC');
  }

  Future<void> save() async {
    final p = await SharedPreferences.getInstance();
    await p.setString('ip', ip);
    await p.setInt('port', port);
    await p.setString('token', token);
    await p.setString('name', name);
  }

  static Future<void> forget() async {
    final p = await SharedPreferences.getInstance();
    await p.clear();
  }
}

/// Broadcasts "SWPAD?" a few times and collects the SW Pads that answer.
Future<List<FoundPc>> discover({Duration wait = const Duration(milliseconds: 1200), int rounds = 3}) async {
  final found = <String, FoundPc>{};
  RawDatagramSocket? sock;
  try {
    sock = await RawDatagramSocket.bind(InternetAddress.anyIPv4, 0);
    sock.broadcastEnabled = true;
    final sub = sock.listen((ev) {
      if (ev != RawSocketEvent.read) return;
      final d = sock!.receive();
      if (d == null) return;
      final reply = utf8.decode(d.data, allowMalformed: true);
      if (!reply.startsWith('SWPAD ')) return;
      final rest = reply.substring(6).trim();
      final sp = rest.indexOf(' ');
      final port = int.tryParse(sp < 0 ? rest : rest.substring(0, sp)) ?? 0;
      final name = sp < 0 ? 'PC' : rest.substring(sp + 1).trim();
      if (port > 0) found[d.address.address] = FoundPc(d.address.address, port, name);
    });
    for (var r = 0; r < rounds && found.isEmpty; r++) {
      sock.send(utf8.encode('SWPAD?'), InternetAddress('255.255.255.255'), discoveryPort);
      await Future.delayed(wait);
    }
    await sub.cancel();
  } catch (_) {
    // No Wi-Fi / broadcast not allowed: nothing found.
  } finally {
    sock?.close();
  }
  return found.values.toList();
}

Future<bool> reachable(Pairing p) async {
  final c = HttpClient()..connectionTimeout = const Duration(seconds: 3);
  try {
    final req = await c.getUrl(Uri.parse('${p.base}/api/state?t=${Uri.encodeComponent(p.token)}'));
    final res = await req.close().timeout(const Duration(seconds: 4));
    await res.drain<void>();
    return res.statusCode == 200;
  } catch (_) {
    return false;
  } finally {
    c.close(force: true);
  }
}

class SwPadApp extends StatelessWidget {
  const SwPadApp({super.key});
  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      title: 'SW Pad',
      debugShowCheckedModeBanner: false,
      theme: ThemeData(
        brightness: Brightness.dark,
        scaffoldBackgroundColor: bg,
        colorScheme: const ColorScheme.dark(primary: accent, surface: panel),
        useMaterial3: true,
      ),
      home: const Start(),
    );
  }
}

/// Opens the pad if this phone is paired, otherwise the setup screen.
class Start extends StatefulWidget {
  const Start({super.key});
  @override
  State<Start> createState() => _StartState();
}

class _StartState extends State<Start> {
  @override
  void initState() {
    super.initState();
    Pairing.load().then((p) {
      if (!mounted) return;
      Navigator.of(context).pushReplacement(MaterialPageRoute(
        builder: (_) => p == null ? const SetupScreen() : PadScreen(pairing: p),
      ));
    });
  }

  @override
  Widget build(BuildContext context) => const Scaffold(body: Center(child: CircularProgressIndicator()));
}

// ── Setup: find the PC, type the code ─────────────────────────────────────────
class SetupScreen extends StatefulWidget {
  const SetupScreen({super.key});
  @override
  State<SetupScreen> createState() => _SetupScreenState();
}

class _SetupScreenState extends State<SetupScreen> {
  List<FoundPc> pcs = [];
  bool searching = false;
  String? message;

  @override
  void initState() {
    super.initState();
    search();
  }

  Future<void> search() async {
    setState(() {
      searching = true;
      message = null;
    });
    final r = await discover();
    if (!mounted) return;
    setState(() {
      pcs = r;
      searching = false;
      if (r.isEmpty) {
        message = 'SW Pad not found. Check that SW Pad is running on the PC and that this phone is on the same Wi-Fi.';
      }
    });
  }

  Future<void> pair(FoundPc pc) async {
    final code = await showDialog<String>(context: context, builder: (_) => CodeDialog(pcName: pc.name));
    if (code == null || code.isEmpty || !mounted) return;
    setState(() => message = 'Pairing with ${pc.name}…');
    final c = HttpClient()..connectionTimeout = const Duration(seconds: 5);
    try {
      final req = await c.getUrl(Uri.parse('http://${pc.ip}:${pc.port}/api/pair?code=${Uri.encodeComponent(code)}'));
      final res = await req.close().timeout(const Duration(seconds: 6));
      final body = jsonDecode(await res.transform(utf8.decoder).join()) as Map<String, dynamic>;
      if (body['ok'] != true) {
        setState(() => message = (body['error'] as String?) ?? 'Pairing failed.');
        return;
      }
      final p = Pairing(pc.ip, pc.port, body['token'] as String, (body['name'] as String?) ?? pc.name);
      await p.save();
      if (!mounted) return;
      Navigator.of(context).pushReplacement(MaterialPageRoute(builder: (_) => PadScreen(pairing: p)));
    } catch (_) {
      if (mounted) setState(() => message = "Couldn't reach SW Pad at ${pc.ip}. Tap Search again.");
    } finally {
      c.close(force: true);
    }
  }

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      body: SafeArea(
        child: Padding(
          padding: const EdgeInsets.fromLTRB(20, 28, 20, 20),
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
            Row(children: [
              ClipRRect(borderRadius: BorderRadius.circular(12), child: Image.asset('assets/logo.png', width: 48, height: 48)),
              const SizedBox(width: 14),
              const Expanded(
                child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
                  Text('SW Pad', style: TextStyle(fontSize: 24, fontWeight: FontWeight.w600)),
                  Text('Button pad for SolidWorks', style: TextStyle(color: Colors.white60)),
                ]),
              ),
            ]),
            const SizedBox(height: 28),
            const Text('Connect to your PC', style: TextStyle(fontSize: 18, fontWeight: FontWeight.w600)),
            const SizedBox(height: 6),
            const Text(
              "SW Pad must be running on the PC (its icon is next to the clock), on the same Wi-Fi as this phone. "
              "Tap your PC, then type the pair code from SW Pad's tray menu.",
              style: TextStyle(color: Colors.white70, height: 1.4),
            ),
            const SizedBox(height: 18),
            Expanded(
              child: searching
                  ? const Center(child: Column(mainAxisSize: MainAxisSize.min, children: [
                      CircularProgressIndicator(),
                      SizedBox(height: 14),
                      Text('Looking for SW Pad on this Wi-Fi…', style: TextStyle(color: Colors.white70)),
                    ]))
                  : ListView(children: [
                      for (final pc in pcs)
                        Card(
                          color: panel,
                          child: ListTile(
                            leading: const Icon(Icons.computer, color: accent),
                            title: Text(pc.name),
                            subtitle: Text('${pc.ip} · port ${pc.port}'),
                            trailing: const Icon(Icons.chevron_right),
                            onTap: () => pair(pc),
                          ),
                        ),
                      if (message != null)
                        Padding(
                          padding: const EdgeInsets.only(top: 12),
                          child: Text(message!, style: const TextStyle(color: Colors.white70, height: 1.4)),
                        ),
                    ]),
            ),
            SizedBox(
              width: double.infinity,
              child: FilledButton.icon(
                onPressed: searching ? null : search,
                icon: const Icon(Icons.refresh),
                label: const Text('Search again'),
              ),
            ),
          ]),
        ),
      ),
    );
  }
}

class CodeDialog extends StatefulWidget {
  final String pcName;
  const CodeDialog({super.key, required this.pcName});
  @override
  State<CodeDialog> createState() => _CodeDialogState();
}

class _CodeDialogState extends State<CodeDialog> {
  final ctl = TextEditingController();
  @override
  Widget build(BuildContext context) {
    return AlertDialog(
      title: Text('Pair with ${widget.pcName}'),
      content: Column(mainAxisSize: MainAxisSize.min, crossAxisAlignment: CrossAxisAlignment.start, children: [
        const Text("On the PC, click SW Pad's icon next to the clock and type the 6-digit code shown there.",
            style: TextStyle(color: Colors.white70)),
        const SizedBox(height: 12),
        TextField(
          controller: ctl,
          autofocus: true,
          keyboardType: TextInputType.number,
          maxLength: 6,
          inputFormatters: [FilteringTextInputFormatter.digitsOnly],
          style: const TextStyle(fontSize: 26, letterSpacing: 8),
          textAlign: TextAlign.center,
          decoration: const InputDecoration(hintText: '000000', counterText: ''),
          onSubmitted: (v) => Navigator.pop(context, v),
        ),
      ]),
      actions: [
        TextButton(onPressed: () => Navigator.pop(context), child: const Text('Cancel')),
        FilledButton(onPressed: () => Navigator.pop(context, ctl.text), child: const Text('Pair')),
      ],
    );
  }
}

// ── The pad ───────────────────────────────────────────────────────────────────
class PadScreen extends StatefulWidget {
  final Pairing pairing;
  const PadScreen({super.key, required this.pairing});
  @override
  State<PadScreen> createState() => _PadScreenState();
}

class _PadScreenState extends State<PadScreen> with WidgetsBindingObserver {
  late final WebViewController web;
  late Pairing p = widget.pairing;
  Timer? watch;
  int misses = 0;
  bool finding = false;
  String? banner;

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    WakelockPlus.enable(); // the screen stays on while the pad is open
    SystemChrome.setEnabledSystemUIMode(SystemUiMode.immersiveSticky);
    web = WebViewController()
      ..setJavaScriptMode(JavaScriptMode.unrestricted)
      ..setBackgroundColor(bg)
      ..loadRequest(Uri.parse('${p.base}/?t=${Uri.encodeComponent(p.token)}'));
    watch = Timer.periodic(const Duration(seconds: 4), (_) => check());
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    watch?.cancel();
    WakelockPlus.disable();
    SystemChrome.setEnabledSystemUIMode(SystemUiMode.edgeToEdge);
    super.dispose();
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    if (state == AppLifecycleState.resumed) {
      WakelockPlus.enable();
      SystemChrome.setEnabledSystemUIMode(SystemUiMode.immersiveSticky);
      check();
    }
  }

  /// Every few seconds: is SW Pad still where we think? After 2 misses, look for it again.
  Future<void> check() async {
    if (finding) return;
    if (await reachable(p)) {
      if (misses >= 2 || banner != null) {
        // Back after a gap: reload so the page shows fresh state.
        web.reload();
      }
      misses = 0;
      if (banner != null && mounted) setState(() => banner = null);
      return;
    }
    misses++;
    if (misses < 2) return;
    finding = true;
    if (mounted) setState(() => banner = 'Looking for SW Pad on ${p.name}…');
    final found = await discover(rounds: 2);
    finding = false;
    if (found.isEmpty) {
      if (mounted) setState(() => banner = "Can't find SW Pad. Is it running on ${p.name}, on this Wi-Fi?");
      return;
    }
    // Prefer the PC we paired with (by name), else the only one answering.
    final match = found.where((f) => f.name == p.name).toList();
    final pc = match.isNotEmpty ? match.first : (found.length == 1 ? found.first : null);
    if (pc == null) return;
    if (pc.ip != p.ip || pc.port != p.port) {
      p = Pairing(pc.ip, pc.port, p.token, p.name);
      await p.save();
      await web.loadRequest(Uri.parse('${p.base}/?t=${Uri.encodeComponent(p.token)}'));
    }
    if (await reachable(p)) {
      misses = 0;
      if (mounted) setState(() => banner = null);
    } else if (mounted) {
      // Found, but our token is refused: SW Pad on that PC was set up again.
      setState(() => banner = 'SW Pad on ${p.name} has a new key. Press Back → Pair with another PC.');
    }
  }

  Future<void> menu() async {
    final choice = await showModalBottomSheet<String>(
      context: context,
      backgroundColor: panel,
      builder: (_) => SafeArea(
        child: Column(mainAxisSize: MainAxisSize.min, children: [
          ListTile(title: Text('Connected to ${p.name}'), subtitle: Text('${p.ip} · port ${p.port}')),
          ListTile(leading: const Icon(Icons.refresh), title: const Text('Reload the pad'), onTap: () => Navigator.pop(context, 'reload')),
          ListTile(leading: const Icon(Icons.link_off), title: const Text('Pair with another PC'), onTap: () => Navigator.pop(context, 'pair')),
          ListTile(leading: const Icon(Icons.close), title: const Text('Close SW Pad'), onTap: () => Navigator.pop(context, 'exit')),
        ]),
      ),
    );
    if (!mounted) return;
    switch (choice) {
      case 'reload':
        web.reload();
      case 'pair':
        await Pairing.forget();
        if (!mounted) return;
        Navigator.of(context).pushReplacement(MaterialPageRoute(builder: (_) => const SetupScreen()));
      case 'exit':
        SystemNavigator.pop();
    }
  }

  @override
  Widget build(BuildContext context) {
    return PopScope(
      canPop: false,
      onPopInvokedWithResult: (didPop, _) {
        if (!didPop) menu(); // Back opens the menu instead of closing the pad by accident
      },
      child: Scaffold(
        body: SafeArea(
          child: Stack(children: [
            WebViewWidget(controller: web),
            if (banner != null)
              Positioned(
                left: 12,
                right: 12,
                bottom: 12,
                child: Material(
                  color: panel,
                  borderRadius: BorderRadius.circular(12),
                  child: Padding(
                    padding: const EdgeInsets.all(12),
                    child: Row(children: [
                      if (finding) const SizedBox(width: 18, height: 18, child: CircularProgressIndicator(strokeWidth: 2)),
                      if (finding) const SizedBox(width: 12),
                      Expanded(child: Text(banner!, style: const TextStyle(color: Colors.white))),
                    ]),
                  ),
                ),
              ),
          ]),
        ),
      ),
    );
  }
}
