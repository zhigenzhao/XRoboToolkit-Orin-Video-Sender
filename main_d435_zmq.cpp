#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <errno.h>
#include <exception>
#include <fcntl.h>
#include <glib-unix.h>
#include <glib.h>
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <signal.h>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include <zmq.h>
#include <opencv2/opencv.hpp>

#include "include/network_helper.hpp"

// Network Protocol Structures
struct CameraRequestData {
  int width;
  int height;
  int fps;
  int bitrate;
  int enableMvHevc;
  int renderMode;
  int port;
  std::string camera;
  std::string ip;

  CameraRequestData()
      : width(1280), height(720), fps(30), bitrate(4000), enableMvHevc(0),
        renderMode(0), port(0) {}
};

struct NetworkDataProtocol {
  std::string command;
  int length;
  std::vector<uint8_t> data;

  NetworkDataProtocol() : length(0) {}
  NetworkDataProtocol(const std::string &cmd, const std::vector<uint8_t> &d)
      : command(cmd), data(d), length(d.size()) {}
};

// Deserialization functions
class CameraRequestDeserializer {
public:
  static CameraRequestData deserialize(const std::vector<uint8_t> &data) {
    if (data.size() < 10) {
      throw std::invalid_argument("Data is too small for valid camera request");
    }

    size_t offset = 0;

    if (data[offset] != 0xCA || data[offset + 1] != 0xFE) {
      throw std::invalid_argument("Invalid magic bytes");
    }
    offset += 2;

    uint8_t version = data[offset++];
    if (version != 1) {
      throw std::invalid_argument("Unsupported protocol version");
    }

    CameraRequestData result;

    if (offset + 28 > data.size()) {
      throw std::invalid_argument("Data too small for integer fields");
    }

    result.width = readInt32(data, offset);
    result.height = readInt32(data, offset + 4);
    result.fps = readInt32(data, offset + 8);
    result.bitrate = readInt32(data, offset + 12);
    result.enableMvHevc = readInt32(data, offset + 16);
    result.renderMode = readInt32(data, offset + 20);
    result.port = readInt32(data, offset + 24);
    offset += 28;

    result.camera = readCompactString(data, offset);
    result.ip = readCompactString(data, offset);

    return result;
  }

private:
  static int32_t readInt32(const std::vector<uint8_t> &data, size_t offset) {
    if (offset + 4 > data.size()) {
      throw std::out_of_range("Not enough data to read int32");
    }
    return static_cast<int32_t>((data[offset]) | (data[offset + 1] << 8) |
                                (data[offset + 2] << 16) |
                                (data[offset + 3] << 24));
  }

  static std::string readCompactString(const std::vector<uint8_t> &data,
                                       size_t &offset) {
    if (offset >= data.size()) {
      throw std::out_of_range("Not enough data to read string length");
    }

    uint8_t length = data[offset++];
    if (length == 0) {
      return std::string();
    }

    if (offset + length > data.size()) {
      throw std::out_of_range("Not enough data to read string content");
    }

    std::string result(reinterpret_cast<const char *>(&data[offset]), length);
    offset += length;
    return result;
  }
};

class NetworkDataProtocolDeserializer {
public:
  static NetworkDataProtocol deserialize(const std::vector<uint8_t> &buffer) {
    if (buffer.size() < 8) {
      throw std::invalid_argument("Buffer too small for valid protocol data");
    }

    size_t offset = 0;

    int32_t commandLength = readInt32(buffer, offset);
    offset += 4;

    if (commandLength < 0 ||
        offset + static_cast<size_t>(commandLength) > buffer.size()) {
      throw std::invalid_argument("Invalid command length");
    }

    std::string command;
    if (commandLength > 0) {
      command = std::string(reinterpret_cast<const char *>(&buffer[offset]),
                            commandLength);
      size_t nullPos = command.find('\0');
      if (nullPos != std::string::npos) {
        command = command.substr(0, nullPos);
      }
    }
    offset += commandLength;

    if (offset + 4 > buffer.size()) {
      throw std::invalid_argument("Buffer too small for data length");
    }

    int32_t dataLength = readInt32(buffer, offset);
    offset += 4;

    if (dataLength < 0 ||
        offset + static_cast<size_t>(dataLength) > buffer.size()) {
      throw std::invalid_argument("Invalid data length");
    }

    std::vector<uint8_t> data;
    if (dataLength > 0) {
      data.assign(buffer.begin() + offset,
                  buffer.begin() + offset + dataLength);
    }

    return NetworkDataProtocol(command, data);
  }

private:
  static int32_t readInt32(const std::vector<uint8_t> &data, size_t offset) {
    if (offset + 4 > data.size()) {
      throw std::out_of_range("Not enough data to read int32");
    }
    return static_cast<int32_t>((data[offset]) | (data[offset + 1] << 8) |
                                (data[offset + 2] << 16) |
                                (data[offset + 3] << 24));
  }
};

// Template helper for C++11 make_unique replacement
template <typename T, typename... Args>
std::unique_ptr<T> make_unique_helper(Args &&...args) {
  return std::unique_ptr<T>(new T(std::forward<Args>(args)...));
}

// Global camera configuration
CameraRequestData current_camera_config;

// Thread-safe global state
std::atomic<bool> stop_requested{false};
std::atomic<bool> streaming_active{false};
std::atomic<bool> send_enabled{false};
std::atomic<bool> preview_enabled{false};

// Thread management
std::unique_ptr<std::thread> listen_thread;
std::unique_ptr<std::thread> streaming_thread;
std::mutex config_mutex;
std::condition_variable streaming_cv;
std::mutex streaming_mutex;

// Network components
std::unique_ptr<TCPClient> sender_ptr;
std::unique_ptr<TCPServer> server_ptr;
std::string send_to_server = "";
int send_to_port = 0;

// ZMQ subscribe address
std::string zmq_sub_address = "tcp://192.168.123.164:5555";

// Forward declarations
void handleOpenCamera(const std::vector<uint8_t> &data);
void handleCloseCamera(const std::vector<uint8_t> &data);
void startStreamingThread();
void stopStreamingThread();
void streamingThreadFunction();
void listenThreadFunction(const std::string &listen_address);

bool initialize_sender() {
  int retry = 10;
  while (retry > 0 && !sender_ptr && !stop_requested.load()) {
    try {
      sender_ptr = std::unique_ptr<TCPClient>(
          new TCPClient(send_to_server, send_to_port));
      std::cout << "Attempting to connect to " << send_to_server << ":"
                << send_to_port << std::endl;
      sender_ptr->connect();
      return true;
    } catch (const TCPException &e) {
      std::cerr << "Failed to connect to server: " << e.what() << std::endl;
      sender_ptr = nullptr;
    }
    std::this_thread::sleep_for(std::chrono::seconds(1));
    retry--;
  }
  return false;
}

GstFlowReturn on_new_sample(GstAppSink *sink, gpointer user_data) {
  GstSample *sample = gst_app_sink_pull_sample(sink);
  if (!sample)
    return GST_FLOW_ERROR;

  GstBuffer *buffer = gst_sample_get_buffer(sample);
  GstMapInfo map;
  if (gst_buffer_map(buffer, &map, GST_MAP_READ)) {
    const uint8_t *data = map.data;
    gsize size = map.size;

    if (send_enabled.load() && sender_ptr && sender_ptr->isConnected() &&
        data && size > 0) {
      try {
        std::vector<uint8_t> packet(4 + size);
        packet[0] = (size >> 24) & 0xFF;
        packet[1] = (size >> 16) & 0xFF;
        packet[2] = (size >> 8) & 0xFF;
        packet[3] = (size)&0xFF;
        std::copy(data, data + size, packet.begin() + 4);

        sender_ptr->sendData(packet);
      } catch (const TCPException &e) {
        std::cerr << "TCP error in on_new_sample: " << e.what() << std::endl;
        streaming_active.store(false);
      } catch (const std::exception &e) {
        std::cerr << "Unexpected error in on_new_sample: " << e.what()
                  << std::endl;
        streaming_active.store(false);
      }
    }

    gst_buffer_unmap(buffer, &map);
  }

  gst_sample_unref(sample);
  return GST_FLOW_OK;
}

void onDataCallback(const std::string &command) {
  std::vector<uint8_t> binaryData(command.begin(), command.end());

  if (binaryData.size() < 4) {
    std::cerr << "Data too small to contain length header" << std::endl;
    return;
  }

  uint32_t bodyLength = (static_cast<uint32_t>(binaryData[0]) << 24) |
                        (static_cast<uint32_t>(binaryData[1]) << 16) |
                        (static_cast<uint32_t>(binaryData[2]) << 8) |
                        static_cast<uint32_t>(binaryData[3]);

  if (4 + bodyLength > binaryData.size()) {
    std::cerr << "Data too small for declared body length. Expected: "
              << (4 + bodyLength) << ", got: " << binaryData.size()
              << std::endl;
    return;
  }

  std::vector<uint8_t> protocolData(binaryData.begin() + 4,
                                    binaryData.begin() + 4 + bodyLength);

  try {
    NetworkDataProtocol protocol =
        NetworkDataProtocolDeserializer::deserialize(protocolData);

    std::cout << "Received protocol command: '" << protocol.command << "'"
              << std::endl;

    if (protocol.command == "OPEN_CAMERA") {
      handleOpenCamera(protocol.data);
    } else if (protocol.command == "CLOSE_CAMERA") {
      handleCloseCamera(protocol.data);
    } else {
      std::cout << "Unknown protocol command: " << protocol.command
                << std::endl;
    }
  } catch (const std::exception &e) {
    std::cout << "Failed to parse as NetworkDataProtocol: " << e.what()
              << std::endl;
  }
}

void onDisconnectCallback() {
  std::cout << "Client disconnected, stopping streaming" << std::endl;
  stopStreamingThread();
}

void listenThreadFunction(const std::string &listen_address) {
  std::cout << "Listen thread started on " << listen_address << std::endl;

  while (!stop_requested.load()) {
    try {
      server_ptr = make_unique_helper<TCPServer>(listen_address);
      server_ptr->setDataCallback(onDataCallback);
      server_ptr->setDisconnectCallback(onDisconnectCallback);
      server_ptr->start();
      std::cout << "TCPServer is listening on " << listen_address << std::endl;

      while (!stop_requested.load() && server_ptr) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }

      if (server_ptr) {
        server_ptr->stop();
        server_ptr = nullptr;
      }

      if (!stop_requested.load()) {
        std::cout << "Waiting for new connection..." << std::endl;
        std::this_thread::sleep_for(std::chrono::seconds(1));
      }

    } catch (const std::exception &e) {
      std::cerr << "Listen thread error: " << e.what() << std::endl;
      if (!stop_requested.load()) {
        std::this_thread::sleep_for(std::chrono::seconds(2));
      }
    }
  }

  std::cout << "Listen thread stopped" << std::endl;
}

void handleOpenCamera(const std::vector<uint8_t> &data) {
  std::cout << "Handling OPEN_CAMERA command" << std::endl;

  try {
    CameraRequestData cameraConfig =
        CameraRequestDeserializer::deserialize(data);

    std::cout << "Camera config - Width: " << cameraConfig.width
              << ", Height: " << cameraConfig.height
              << ", FPS: " << cameraConfig.fps
              << ", Bitrate: " << cameraConfig.bitrate
              << ", IP: " << cameraConfig.ip << ", Port: " << cameraConfig.port
              << ", type: " << cameraConfig.camera << std::endl;

    if (cameraConfig.camera != "D435I") {
      std::cout << "Unsupported camera type: " << cameraConfig.camera
                << ". Only 'D435I' is supported." << std::endl;
      return;
    }

    {
      std::lock_guard<std::mutex> lock(config_mutex);
      current_camera_config = cameraConfig;
    }

    send_to_server = cameraConfig.ip;
    send_to_port = cameraConfig.port;

    std::cout << "Updated sender target to " << send_to_server << ":"
              << send_to_port << std::endl;

    startStreamingThread();

  } catch (const std::exception &e) {
    std::cerr << "Failed to parse camera config: " << e.what() << std::endl;
    if (!send_to_server.empty() && send_to_port > 0) {
      startStreamingThread();
    } else {
      std::cerr
          << "No valid server configuration available, cannot start streaming"
          << std::endl;
    }
  }
}

void handleCloseCamera(const std::vector<uint8_t> &data) {
  std::cout << "Handling CLOSE_CAMERA command" << std::endl;
  stopStreamingThread();
}

void startStreamingThread() {
  std::lock_guard<std::mutex> lock(streaming_mutex);
  if (streaming_thread && streaming_thread->joinable()) {
    std::cout << "Streaming thread already running" << std::endl;
    return;
  }

  streaming_active.store(true);
  streaming_thread = make_unique_helper<std::thread>(streamingThreadFunction);
  std::cout << "Started streaming thread" << std::endl;
}

void stopStreamingThread() {
  std::lock_guard<std::mutex> lock(streaming_mutex);

  streaming_active.store(false);
  send_enabled.store(false);

  if (sender_ptr && sender_ptr->isConnected()) {
    sender_ptr->disconnect();
  }
  sender_ptr = nullptr;

  if (streaming_thread && streaming_thread->joinable()) {
    streaming_cv.notify_all();
    streaming_thread->join();
    streaming_thread = nullptr;
    std::cout << "Stopped streaming thread" << std::endl;
  }
}

void streamingThreadFunction() {
  std::cout << "Streaming thread started" << std::endl;

  void *zmq_ctx = nullptr;
  void *zmq_sock = nullptr;

  try {
    if (!initialize_sender()) {
      std::cerr << "Failed to initialize sender, streaming thread stopping"
                << std::endl;
      return;
    }

    send_enabled.store(true);

    CameraRequestData config;
    {
      std::lock_guard<std::mutex> lock(config_mutex);
      config = current_camera_config;
    }

    // Initialize ZMQ subscriber
    zmq_ctx = zmq_ctx_new();
    if (!zmq_ctx) {
      std::cerr << "Failed to create ZMQ context" << std::endl;
      return;
    }

    zmq_sock = zmq_socket(zmq_ctx, ZMQ_SUB);
    if (!zmq_sock) {
      std::cerr << "Failed to create ZMQ socket" << std::endl;
      zmq_ctx_destroy(zmq_ctx);
      return;
    }

    // Subscribe to all messages
    zmq_setsockopt(zmq_sock, ZMQ_SUBSCRIBE, "", 0);

    // Set receive high water mark to drop old frames
    int hwm = 2;
    zmq_setsockopt(zmq_sock, ZMQ_RCVHWM, &hwm, sizeof(hwm));

    // Set receive timeout so we can check stop_requested
    int timeout_ms = 500;
    zmq_setsockopt(zmq_sock, ZMQ_RCVTIMEO, &timeout_ms, sizeof(timeout_ms));

    std::cout << "Connecting to ZMQ publisher at " << zmq_sub_address
              << std::endl;
    if (zmq_connect(zmq_sock, zmq_sub_address.c_str()) != 0) {
      std::cerr << "Failed to connect ZMQ socket: " << zmq_strerror(zmq_errno())
                << std::endl;
      zmq_close(zmq_sock);
      zmq_ctx_destroy(zmq_ctx);
      return;
    }

    // Receive first frame to learn actual dimensions
    std::cout << "Waiting for first ZMQ frame to detect resolution..."
              << std::endl;

    int actual_width = 0;
    int actual_height = 0;
    int actual_fps = config.fps > 0 ? config.fps : 60;

    while (streaming_active.load() && !stop_requested.load()) {
      zmq_msg_t msg;
      zmq_msg_init(&msg);
      int rc = zmq_msg_recv(&msg, zmq_sock, 0);
      if (rc < 0) {
        zmq_msg_close(&msg);
        if (zmq_errno() == EAGAIN) {
          continue; // timeout, check stop flag
        }
        std::cerr << "ZMQ recv error: " << zmq_strerror(zmq_errno())
                  << std::endl;
        zmq_close(zmq_sock);
        zmq_ctx_destroy(zmq_ctx);
        return;
      }

      size_t msg_size = zmq_msg_size(&msg);
      uint8_t *msg_data = static_cast<uint8_t *>(zmq_msg_data(&msg));

      if (msg_size < 16) {
        std::cerr << "ZMQ message too small for header: " << msg_size
                  << std::endl;
        zmq_msg_close(&msg);
        continue;
      }

      // Parse 16-byte header: [width(4)][height(4)][rgb_jpeg_len(4)][depth_data_len(4)]
      memcpy(&actual_width, msg_data, 4);
      memcpy(&actual_height, msg_data + 4, 4);

      std::cout << "Detected ZMQ stream resolution: " << actual_width << "x"
                << actual_height << std::endl;
      zmq_msg_close(&msg);
      break;
    }

    if (actual_width <= 0 || actual_height <= 0) {
      std::cerr << "Failed to detect stream resolution" << std::endl;
      zmq_close(zmq_sock);
      zmq_ctx_destroy(zmq_ctx);
      return;
    }

    // Convert bitrate from bps to kbps for x264enc
    int bitrate_kbps = config.bitrate / 1000;
    if (bitrate_kbps <= 0) {
      bitrate_kbps = 1000; // default 1000 kbps
    }

    // Build GStreamer pipeline with appsrc
    std::string pipeline_desc;
    std::string src =
        "appsrc name=mysource is-live=true format=time "
        "caps=video/x-raw,format=BGR,width=" +
        std::to_string(actual_width) + ",height=" +
        std::to_string(actual_height) +
        ",framerate=" + std::to_string(actual_fps) +
        "/1 ! "
        "videoconvert ! video/x-raw,format=I420 ! ";

    if (preview_enabled.load()) {
      pipeline_desc =
          src + "tee name=t "
                "t. ! queue ! x264enc tune=zerolatency bitrate=" +
          std::to_string(bitrate_kbps) +
          " speed-preset=ultrafast ! "
          "appsink name=mysink emit-signals=true sync=false "
          "t. ! queue ! videoconvert ! ximagesink sync=false";
    } else {
      pipeline_desc = src + "x264enc tune=zerolatency bitrate=" +
                      std::to_string(bitrate_kbps) +
                      " speed-preset=ultrafast ! "
                      "appsink name=mysink emit-signals=true sync=false";
    }

    g_print("Pipeline: %s\n", pipeline_desc.c_str());

    GError *error = nullptr;
    GstElement *pipeline = gst_parse_launch(pipeline_desc.c_str(), &error);
    if (!pipeline) {
      g_printerr("Failed to create pipeline: %s\n", error->message);
      g_clear_error(&error);
      zmq_close(zmq_sock);
      zmq_ctx_destroy(zmq_ctx);
      return;
    }
    if (error) {
      g_printerr("Pipeline warning: %s\n", error->message);
      g_clear_error(&error);
    }

    GstElement *appsink = gst_bin_get_by_name(GST_BIN(pipeline), "mysink");
    if (!appsink) {
      g_printerr("Failed to get appsink element\n");
      gst_object_unref(pipeline);
      zmq_close(zmq_sock);
      zmq_ctx_destroy(zmq_ctx);
      return;
    }

    GstElement *appsrc = gst_bin_get_by_name(GST_BIN(pipeline), "mysource");
    if (!appsrc) {
      g_printerr("Failed to get appsrc element\n");
      gst_object_unref(appsink);
      gst_object_unref(pipeline);
      zmq_close(zmq_sock);
      zmq_ctx_destroy(zmq_ctx);
      return;
    }

    g_signal_connect(appsink, "new-sample", G_CALLBACK(on_new_sample), nullptr);

    GstStateChangeReturn ret =
        gst_element_set_state(pipeline, GST_STATE_PLAYING);
    if (ret == GST_STATE_CHANGE_FAILURE) {
      g_printerr("Failed to set pipeline to PLAYING state\n");
      gst_object_unref(appsrc);
      gst_object_unref(appsink);
      gst_object_unref(pipeline);
      zmq_close(zmq_sock);
      zmq_ctx_destroy(zmq_ctx);
      return;
    }

    std::cout << "Streaming started (ZMQ → H.264 → TCP)..." << std::endl;

    // Main loop: receive ZMQ frames, decode JPEG, push into appsrc
    auto start_time = std::chrono::steady_clock::now();

    while (streaming_active.load() && !stop_requested.load()) {
      zmq_msg_t msg;
      zmq_msg_init(&msg);
      int rc = zmq_msg_recv(&msg, zmq_sock, 0);
      if (rc < 0) {
        zmq_msg_close(&msg);
        if (zmq_errno() == EAGAIN) {
          continue; // timeout, check stop flag
        }
        std::cerr << "ZMQ recv error: " << zmq_strerror(zmq_errno())
                  << std::endl;
        break;
      }

      size_t msg_size = zmq_msg_size(&msg);
      uint8_t *msg_data = static_cast<uint8_t *>(zmq_msg_data(&msg));

      if (msg_size < 16) {
        zmq_msg_close(&msg);
        continue;
      }

      // Parse header
      int32_t w, h, rgb_jpeg_len, depth_data_len;
      memcpy(&w, msg_data, 4);
      memcpy(&h, msg_data + 4, 4);
      memcpy(&rgb_jpeg_len, msg_data + 8, 4);
      memcpy(&depth_data_len, msg_data + 12, 4);

      if (rgb_jpeg_len <= 0 || 16 + static_cast<size_t>(rgb_jpeg_len) > msg_size) {
        zmq_msg_close(&msg);
        continue;
      }

      // Decode JPEG to BGR cv::Mat
      std::vector<uint8_t> jpeg_data(msg_data + 16,
                                     msg_data + 16 + rgb_jpeg_len);
      zmq_msg_close(&msg);

      cv::Mat bgr = cv::imdecode(jpeg_data, cv::IMREAD_COLOR);
      if (bgr.empty()) {
        std::cerr << "Failed to decode JPEG frame" << std::endl;
        continue;
      }

      // Push BGR frame into appsrc
      size_t frame_size = bgr.total() * bgr.elemSize();
      GstBuffer *gst_buf = gst_buffer_new_allocate(nullptr, frame_size, nullptr);
      GstMapInfo map;
      gst_buffer_map(gst_buf, &map, GST_MAP_WRITE);
      memcpy(map.data, bgr.data, frame_size);
      gst_buffer_unmap(gst_buf, &map);

      auto now = std::chrono::steady_clock::now();
      auto elapsed_ns =
          std::chrono::duration_cast<std::chrono::nanoseconds>(now - start_time)
              .count();
      GST_BUFFER_PTS(gst_buf) = static_cast<GstClockTime>(elapsed_ns);
      GST_BUFFER_DURATION(gst_buf) = GST_CLOCK_TIME_NONE;

      GstFlowReturn flow_ret =
          gst_app_src_push_buffer(GST_APP_SRC(appsrc), gst_buf);
      if (flow_ret != GST_FLOW_OK) {
        std::cerr << "appsrc push failed: " << flow_ret << std::endl;
        break;
      }
    }

    std::cout << "Streaming loop ended, cleaning up..." << std::endl;

    gst_app_src_end_of_stream(GST_APP_SRC(appsrc));
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(appsrc);
    gst_object_unref(appsink);
    gst_object_unref(pipeline);

    zmq_close(zmq_sock);
    zmq_sock = nullptr;
    zmq_ctx_destroy(zmq_ctx);
    zmq_ctx = nullptr;

  } catch (const std::exception &e) {
    std::cerr << "Streaming thread error: " << e.what() << std::endl;
    if (zmq_sock) zmq_close(zmq_sock);
    if (zmq_ctx) zmq_ctx_destroy(zmq_ctx);
  }

  std::cout << "Streaming thread finished" << std::endl;
}

void handle_sigint_threaded(int) {
  std::cout << "\nSIGINT received. Stopping all threads..." << std::endl;
  stop_requested.store(true);

  stopStreamingThread();

  if (server_ptr) {
    server_ptr->stop();
    server_ptr = nullptr;
  }

  streaming_cv.notify_all();
}

int main(int argc, char *argv[]) {
  gst_init(&argc, &argv);

  bool preview_enabled_local = false;
  bool listen_enabled = false;
  bool send_enabled_mode = false;
  std::string listen_address = "";
  std::string server_ip = "127.0.0.1";
  int server_port = 12345;

  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--preview") {
      preview_enabled_local = true;
    } else if (arg == "--listen" && i + 1 < argc) {
      listen_enabled = true;
      listen_address = argv[++i];
    } else if (arg == "--send") {
      send_enabled_mode = true;
    } else if (arg == "--server" && i + 1 < argc) {
      server_ip = argv[++i];
    } else if (arg == "--port" && i + 1 < argc) {
      server_port = std::stoi(argv[++i]);
    } else if (arg == "--zmq-sub" && i + 1 < argc) {
      zmq_sub_address = argv[++i];
    } else if (arg == "--help") {
      std::cout << "Usage: " << argv[0] << " [options]\n";
      std::cout << "Options:\n";
      std::cout << "  --zmq-sub ADDR ZMQ subscribe address (default: "
                   "tcp://192.168.123.164:5555)\n";
      std::cout << "  --preview      Enable video preview\n";
      std::cout << "  --listen ADDR  Listen for control commands on address "
                   "(IP:PORT)\n";
      std::cout << "  --send         Send video stream directly to server\n";
      std::cout
          << "  --server IP    Server IP address (default: 127.0.0.1)\n";
      std::cout << "  --port PORT    Server port (default: 12345)\n";
      std::cout << "  --help         Show this help message\n";
      return 0;
    }
  }

  preview_enabled.store(preview_enabled_local);

  // Preview-only mode: subscribe to ZMQ and display locally
  if (preview_enabled_local && !send_enabled_mode && !listen_enabled) {
    signal(SIGINT, handle_sigint_threaded);

    // Use a dummy sender config — send_enabled stays false
    send_to_server = "127.0.0.1";
    send_to_port = 12345;

    {
      std::lock_guard<std::mutex> lock(config_mutex);
      current_camera_config.width = 424;
      current_camera_config.height = 240;
      current_camera_config.fps = 60;
      current_camera_config.bitrate = 1000000;
    }

    // For preview-only, we run the streaming thread but without TCP sending
    // Override: don't initialize sender, just run ZMQ → GStreamer preview
    streaming_active.store(true);

    // Initialize ZMQ and GStreamer inline for preview-only
    void *zmq_ctx = zmq_ctx_new();
    void *zmq_sock = zmq_socket(zmq_ctx, ZMQ_SUB);
    zmq_setsockopt(zmq_sock, ZMQ_SUBSCRIBE, "", 0);
    int hwm = 2;
    zmq_setsockopt(zmq_sock, ZMQ_RCVHWM, &hwm, sizeof(hwm));
    int timeout_ms = 500;
    zmq_setsockopt(zmq_sock, ZMQ_RCVTIMEO, &timeout_ms, sizeof(timeout_ms));

    std::cout << "Connecting to ZMQ publisher at " << zmq_sub_address
              << std::endl;
    if (zmq_connect(zmq_sock, zmq_sub_address.c_str()) != 0) {
      std::cerr << "Failed to connect ZMQ socket: " << zmq_strerror(zmq_errno())
                << std::endl;
      zmq_close(zmq_sock);
      zmq_ctx_destroy(zmq_ctx);
      return -1;
    }

    // Wait for first frame
    std::cout << "Waiting for first ZMQ frame..." << std::endl;
    int actual_width = 0, actual_height = 0;

    while (!stop_requested.load()) {
      zmq_msg_t msg;
      zmq_msg_init(&msg);
      int rc = zmq_msg_recv(&msg, zmq_sock, 0);
      if (rc < 0) {
        zmq_msg_close(&msg);
        if (zmq_errno() == EAGAIN) continue;
        std::cerr << "ZMQ recv error: " << zmq_strerror(zmq_errno())
                  << std::endl;
        zmq_close(zmq_sock);
        zmq_ctx_destroy(zmq_ctx);
        return -1;
      }
      size_t msg_size = zmq_msg_size(&msg);
      uint8_t *msg_data = static_cast<uint8_t *>(zmq_msg_data(&msg));
      if (msg_size >= 16) {
        memcpy(&actual_width, msg_data, 4);
        memcpy(&actual_height, msg_data + 4, 4);
        zmq_msg_close(&msg);
        break;
      }
      zmq_msg_close(&msg);
    }

    if (actual_width <= 0 || actual_height <= 0) {
      std::cerr << "Failed to detect stream resolution" << std::endl;
      zmq_close(zmq_sock);
      zmq_ctx_destroy(zmq_ctx);
      return -1;
    }

    std::cout << "Detected resolution: " << actual_width << "x"
              << actual_height << std::endl;

    int fps = current_camera_config.fps;
    std::string pipeline_desc =
        "appsrc name=mysource is-live=true format=time "
        "caps=video/x-raw,format=BGR,width=" +
        std::to_string(actual_width) + ",height=" +
        std::to_string(actual_height) +
        ",framerate=" + std::to_string(fps) +
        "/1 ! "
        "videoconvert ! ximagesink sync=false";

    g_print("Pipeline: %s\n", pipeline_desc.c_str());

    GError *error = nullptr;
    GstElement *pipeline = gst_parse_launch(pipeline_desc.c_str(), &error);
    if (!pipeline) {
      g_printerr("Failed to create pipeline: %s\n", error->message);
      g_clear_error(&error);
      zmq_close(zmq_sock);
      zmq_ctx_destroy(zmq_ctx);
      return -1;
    }
    if (error) {
      g_printerr("Pipeline warning: %s\n", error->message);
      g_clear_error(&error);
    }

    GstElement *appsrc = gst_bin_get_by_name(GST_BIN(pipeline), "mysource");
    if (!appsrc) {
      g_printerr("Failed to get appsrc element\n");
      gst_object_unref(pipeline);
      zmq_close(zmq_sock);
      zmq_ctx_destroy(zmq_ctx);
      return -1;
    }

    GstStateChangeReturn ret =
        gst_element_set_state(pipeline, GST_STATE_PLAYING);
    if (ret == GST_STATE_CHANGE_FAILURE) {
      g_printerr("Failed to set pipeline to PLAYING state\n");
      gst_object_unref(appsrc);
      gst_object_unref(pipeline);
      zmq_close(zmq_sock);
      zmq_ctx_destroy(zmq_ctx);
      return -1;
    }

    g_print("Preview started (ZMQ → display). Press Ctrl+C to stop.\n");

    auto start_time = std::chrono::steady_clock::now();

    while (!stop_requested.load()) {
      zmq_msg_t msg;
      zmq_msg_init(&msg);
      int rc = zmq_msg_recv(&msg, zmq_sock, 0);
      if (rc < 0) {
        zmq_msg_close(&msg);
        if (zmq_errno() == EAGAIN) continue;
        break;
      }

      size_t msg_size = zmq_msg_size(&msg);
      uint8_t *msg_data = static_cast<uint8_t *>(zmq_msg_data(&msg));
      if (msg_size < 16) {
        zmq_msg_close(&msg);
        continue;
      }

      int32_t w, h, rgb_jpeg_len, depth_data_len;
      memcpy(&w, msg_data, 4);
      memcpy(&h, msg_data + 4, 4);
      memcpy(&rgb_jpeg_len, msg_data + 8, 4);
      memcpy(&depth_data_len, msg_data + 12, 4);

      if (rgb_jpeg_len <= 0 ||
          16 + static_cast<size_t>(rgb_jpeg_len) > msg_size) {
        zmq_msg_close(&msg);
        continue;
      }

      std::vector<uint8_t> jpeg_data(msg_data + 16,
                                     msg_data + 16 + rgb_jpeg_len);
      zmq_msg_close(&msg);

      cv::Mat bgr = cv::imdecode(jpeg_data, cv::IMREAD_COLOR);
      if (bgr.empty()) continue;

      size_t frame_size = bgr.total() * bgr.elemSize();
      GstBuffer *gst_buf =
          gst_buffer_new_allocate(nullptr, frame_size, nullptr);
      GstMapInfo map;
      gst_buffer_map(gst_buf, &map, GST_MAP_WRITE);
      memcpy(map.data, bgr.data, frame_size);
      gst_buffer_unmap(gst_buf, &map);

      auto now = std::chrono::steady_clock::now();
      auto elapsed_ns =
          std::chrono::duration_cast<std::chrono::nanoseconds>(now - start_time)
              .count();
      GST_BUFFER_PTS(gst_buf) = static_cast<GstClockTime>(elapsed_ns);
      GST_BUFFER_DURATION(gst_buf) = GST_CLOCK_TIME_NONE;

      GstFlowReturn flow_ret =
          gst_app_src_push_buffer(GST_APP_SRC(appsrc), gst_buf);
      if (flow_ret != GST_FLOW_OK) break;
    }

    g_print("\nStopping pipeline...\n");
    gst_app_src_end_of_stream(GST_APP_SRC(appsrc));
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(appsrc);
    gst_object_unref(pipeline);
    zmq_close(zmq_sock);
    zmq_ctx_destroy(zmq_ctx);
    return 0;
  }

  // --send or --listen modes use threaded approach
  if (!listen_enabled && !send_enabled_mode) {
    std::cerr << "Error: Either --listen, --send, or --preview option is "
                 "required"
              << std::endl;
    return -1;
  }

  signal(SIGINT, handle_sigint_threaded);

  if (send_enabled_mode) {
    if (server_ip.empty() || server_port == 0) {
      std::cerr
          << "Error: --send mode requires both --server and --port options"
          << std::endl;
      return -1;
    }

    send_to_server = server_ip;
    send_to_port = server_port;

    std::cout << "Starting D435i ZMQ video streaming to " << send_to_server
              << ":" << send_to_port << "..." << std::endl;

    {
      std::lock_guard<std::mutex> lock(config_mutex);
      current_camera_config.width = 424;
      current_camera_config.height = 240;
      current_camera_config.fps = 60;
      current_camera_config.bitrate = 1000000;
      current_camera_config.ip = send_to_server;
      current_camera_config.port = send_to_port;
    }

    startStreamingThread();

    std::cout << "Streaming started. Press Ctrl+C to stop." << std::endl;

    while (!stop_requested.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

  } else if (listen_enabled) {
    std::cout << "Starting D435i ZMQ video streaming server..." << std::endl;

    listen_thread =
        make_unique_helper<std::thread>(listenThreadFunction, listen_address);

    std::cout << "Server started. Press Ctrl+C to stop." << std::endl;

    while (!stop_requested.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    if (listen_thread && listen_thread->joinable()) {
      listen_thread->join();
    }
  }

  std::cout << "Shutting down..." << std::endl;
  stopStreamingThread();
  std::cout << "All threads stopped. Exiting." << std::endl;
  return 0;
}
