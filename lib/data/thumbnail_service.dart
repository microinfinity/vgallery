import 'dart:io';
import 'dart:typed_data';
import 'dart:ffi' as ffi;
import 'dart:isolate';
import 'package:ffi/ffi.dart';
import 'package:path/path.dart' as p;

// C API bindings
typedef generate_thumbnail_ffi_c = ffi.Pointer<Utf8> Function(
    ffi.Pointer<Utf8> uri, ffi.Pointer<Utf8> mime_type);
typedef get_thumbnail_path_ffi_c = ffi.Pointer<Utf8> Function(
    ffi.Pointer<Utf8> uri);
typedef get_image_dimensions_ffi_c = ffi.Int32 Function(
    ffi.Pointer<Utf8> path, ffi.Pointer<ffi.Int32> width, ffi.Pointer<ffi.Int32> height);
typedef free_string_ffi_c = ffi.Void Function(ffi.Pointer<Utf8> ptr);

typedef GenerateThumbnailFfiDart = ffi.Pointer<Utf8> Function(
    ffi.Pointer<Utf8> uri, ffi.Pointer<Utf8> mimeType);
typedef GetThumbnailPathFfiDart = ffi.Pointer<Utf8> Function(
    ffi.Pointer<Utf8> uri);
typedef GetImageDimensionsFfiDart = int Function(
    ffi.Pointer<Utf8> path, ffi.Pointer<ffi.Int32> width, ffi.Pointer<ffi.Int32> height);
typedef FreeStringFfiDart = void Function(ffi.Pointer<Utf8> ptr);

class ThumbnailLib {
  static final ffi.DynamicLibrary _dylib =
      ffi.DynamicLibrary.open('libthumbnail.so');

  static final GenerateThumbnailFfiDart generateThumbnail = _dylib
      .lookup<ffi.NativeFunction<generate_thumbnail_ffi_c>>('generate_thumbnail_ffi')
      .asFunction<GenerateThumbnailFfiDart>();

  static final GetThumbnailPathFfiDart getThumbnailPath = _dylib
      .lookup<ffi.NativeFunction<get_thumbnail_path_ffi_c>>('get_thumbnail_path_ffi')
      .asFunction<GetThumbnailPathFfiDart>();

  static final GetImageDimensionsFfiDart getImageDimensions = _dylib
      .lookup<ffi.NativeFunction<get_image_dimensions_ffi_c>>('get_image_dimensions_ffi')
      .asFunction<GetImageDimensionsFfiDart>();

  static final FreeStringFfiDart freeString = _dylib
      .lookup<ffi.NativeFunction<free_string_ffi_c>>('free_string_ffi')
      .asFunction<FreeStringFfiDart>();
}

/// خدمة توليد وتخزين الـ Thumbnails باستخدام FFI والمكتبة المشتركة لمدير الملفات
class ThumbnailService {
  static const int thumbnailSize = 256; // Matching AetherFiles large thumbnail size

  /// تهيئة مجلد الكاش (بما يطابق AetherFiles و Freedesktop Spec)
  Future<String> get cachePath async {
    final home = Platform.environment['HOME'] ?? '';
    final xdgCache = Platform.environment['XDG_CACHE_HOME'];
    final baseCache = xdgCache != null && xdgCache.isNotEmpty
        ? xdgCache
        : p.join(home, '.cache');
    return p.join(baseCache, 'thumbnails', 'large');
  }

  /// الحصول على نوع الـ MIME بناءً على الامتداد
  String _getMimeType(String filePath) {
    final ext = p.extension(filePath).toLowerCase();
    if (ext == '.mp4' || ext == '.mkv' || ext == '.avi' || ext == '.mov' || ext == '.webm') {
      return 'video/mp4';
    }
    if (ext == '.png') return 'image/png';
    if (ext == '.webp') return 'image/webp';
    if (ext == '.gif') return 'image/gif';
    if (ext == '.bmp') return 'image/bmp';
    return 'image/jpeg'; // Default fallback
  }

  /// الحصول على مسار الكاش للصورة المصغرة محلياً بدون تجميد
  String _getCachedPath(String uri) {
    final uriPtr = uri.toNativeUtf8();
    final pathPtr = ThumbnailLib.getThumbnailPath(uriPtr);
    final path = pathPtr.toDartString();
    ThumbnailLib.freeString(pathPtr);
    malloc.free(uriPtr);
    return path;
  }

  /// الحصول على أبعاد الصورة بسرعة فائقة عن طريق قراءة الهيدر باستخدام FFI
  Map<String, int>? getImageDimensions(String filePath) {
    final pathPtr = filePath.toNativeUtf8();
    final wPtr = calloc<ffi.Int32>();
    final hPtr = calloc<ffi.Int32>();
    try {
      final success = ThumbnailLib.getImageDimensions(pathPtr, wPtr, hPtr);
      if (success != 0) {
        return {'width': wPtr.value, 'height': hPtr.value};
      }
    } catch (e) {
      // ignore
    } finally {
      malloc.free(pathPtr);
      calloc.free(wPtr);
      calloc.free(hPtr);
    }
    return null;
  }

  /// تشغيل استدعاء FFI لتوليد وحفظ الثمنيل في خيط معالجة منفصل (Isolate)
  static Future<String?> _generateThumbnailNative(String uri, String mimeType) async {
    return await Isolate.run(() {
      final uriPtr = uri.toNativeUtf8();
      final mimeTypePtr = mimeType.toNativeUtf8();
      try {
        final pathPtr = ThumbnailLib.generateThumbnail(uriPtr, mimeTypePtr);
        if (pathPtr == ffi.nullptr) return null;
        final path = pathPtr.toDartString();
        ThumbnailLib.freeString(pathPtr);
        return path;
      } catch (e) {
        return null;
      } finally {
        malloc.free(uriPtr);
        malloc.free(mimeTypePtr);
      }
    });
  }

  /// توليد أو استرجاع Thumbnail
  Future<Uint8List?> getThumbnail(String imagePath) async {
    try {
      final uri = Uri.file(imagePath).toString();

      // تحسين فوري: التحقق من وجود الصورة مسبقاً في الكاش على الخيط الرئيسي 
      // لتفادي إنشاء Isolate غير ضروري (توفير وقت هائل!)
      final thumbPath = _getCachedPath(uri);
      final file = File(thumbPath);
      if (file.existsSync()) {
        return await file.readAsBytes();
      }

      // إذا لم تكن موجودة، نقوم بتوليدها في Isolate خلفي
      final mimeType = _getMimeType(imagePath);
      final generatedPath = await _generateThumbnailNative(uri, mimeType);
      if (generatedPath != null) {
        final genFile = File(generatedPath);
        if (await genFile.exists()) {
          return await genFile.readAsBytes();
        }
      }
    } catch (e) {
      // تجاهل الأخطاء والإرجاع بقيمة فارغة
    }
    return null;
  }

  /// توليد Thumbnails لمجموعة صور
  Future<Map<String, Uint8List>> generateBatchThumbnails(
    List<String> imagePaths,
  ) async {
    final results = <String, Uint8List>{};

    // معالجة بالتوازي (4 في نفس الوقت)
    const batchSize = 4;
    for (var i = 0; i < imagePaths.length; i += batchSize) {
      final batch = imagePaths.skip(i).take(batchSize);
      final futures = batch.map((path) async {
        final thumb = await getThumbnail(path);
        if (thumb != null) {
          results[path] = thumb;
        }
      });
      await Future.wait(futures);
    }

    return results;
  }

  /// تنظيف Cache قديم
  Future<void> clearCache() async {
    final cache = await cachePath;
    final dir = Directory(cache);
    if (await dir.exists()) {
      await dir.delete(recursive: true);
      await dir.create(recursive: true);
    }
  }

  /// حجم Cache الحالي
  Future<int> getCacheSize() async {
    final cache = await cachePath;
    final dir = Directory(cache);
    if (!await dir.exists()) return 0;

    int size = 0;
    await for (final entity in dir.list(recursive: true)) {
      if (entity is File) {
        size += await entity.length();
      }
    }
    return size;
  }
}
