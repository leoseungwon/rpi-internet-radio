"use strict";

const $ = (id) => document.getElementById(id);
const errors = {
  authentication: "Wi-Fi 인증에 실패했습니다. 비밀번호를 확인해 주세요.",
  "ssid-unavailable": "해당 Wi-Fi를 찾을 수 없습니다. 이름과 공유기 상태를 확인해 주세요.",
  dhcp: "공유기에서 IP 주소를 받지 못했습니다. 공유기를 확인하고 다시 시도해 주세요.",
  timeout: "연결 시간이 초과됐습니다. Wi-Fi 이름과 비밀번호를 확인해 주세요.",
  "connection-failed": "Wi-Fi 연결에 실패했습니다. 입력한 정보를 확인해 주세요.",
  "network-manager": "Wi-Fi 연결 처리 중 오류가 발생했습니다. 다시 시도해 주세요.",
  unavailable: "Wi-Fi 설정 모드가 끝났습니다. 다시 설정 모드를 열어 주세요.",
  invalid: "Wi-Fi 이름, 보안 방식과 비밀번호를 확인해 주세요.",
  busy: "이미 요청을 처리하고 있습니다. 잠시 기다려 주세요.",
  forbidden: "설정 세션이 만료됐습니다. 페이지를 새로 열어 주세요.",
};
const securityText = {
  "wpa-psk": "WPA2 개인용", sae: "WPA3 개인용", open: "개방형",
  owe: "Enhanced Open", unsupported: "지원하지 않는 보안",
};
let csrf = "";
let networks = [];
let submitted = false;

function status(text, error = false) {
  $("status").textContent = text;
  $("status").toggleAttribute("data-error", error);
}

async function api(path, data) {
  const options = data ? {
    method: "POST",
    headers: { "Content-Type": "application/json", "X-Radio-CSRF": csrf },
    body: JSON.stringify(data),
  } : {};
  const response = await fetch("/api/" + path, options);
  const result = await response.json();
  if (!response.ok || result.error) {
    throw Error(errors[result.error] || "설정 페이지 연결을 확인하고 다시 시도해 주세요.");
  }
  return result;
}

function selected() {
  if ($("manual").open) {
    return { ssid: $("ssid").value, security: $("security").value, hidden: $("hidden").checked };
  }
  const network = $("networks").value === "" ? null : networks[Number($("networks").value)];
  return network ? { ssid: network.ssid, security: network.security, hidden: false } : null;
}

function updateForm() {
  const network = selected();
  $("password-field").hidden = !network || !["wpa-psk", "sae"].includes(network.security);
  $("submit").disabled = !csrf || submitted || !network || !network.ssid;
  $("power").disabled = !csrf || submitted;
  $("refresh").disabled = submitted;
  $("cancel").disabled = submitted;
}

function resetPassword() {
  $("password").value = "";
  $("password").type = "password";
  $("toggle").textContent = "보기";
  $("toggle").setAttribute("aria-pressed", "false");
}

async function refresh() {
  const select = $("networks");
  const previous = select.value === "" ? null : networks[Number(select.value)];
  $("refresh").disabled = true;
  try {
    const result = await api("status");
    networks = result.networks;
    select.replaceChildren(new Option("Wi-Fi 선택", ""));
    networks.forEach((network, i) => {
      const option = new Option(
        `${network.ssid} · 신호 ${network.strength}% · ${securityText[network.security]}`, i,
      );
      option.disabled = network.security === "unsupported";
      select.append(option);
    });
    const next = previous ? networks.findIndex((network) =>
      network.ssid === previous.ssid && network.security === previous.security) : -1;
    if (next >= 0) select.value = String(next);
    else if (previous && !$("manual").open) resetPassword();
    $("previous").hidden = !result.profiles.length;
    $("cancel").hidden = !result.can_cancel;
    $("profiles").replaceChildren();
    for (const profile of result.profiles) {
      const row = document.createElement("li");
      const name = document.createElement("span");
      name.textContent = profile.ssid;
      const forget = document.createElement("button");
      forget.type = "button";
      forget.className = "secondary";
      forget.textContent = "삭제";
      forget.setAttribute("aria-label", profile.ssid + " 삭제");
      forget.addEventListener("click", async () => {
        if (!window.confirm(`‘${profile.ssid}’ Wi-Fi를 삭제할까요?`)) return;
        try {
          await api("forget", { id: profile.id });
          await refresh();
        } catch (error) {
          status(error.message, true);
        }
      });
      row.append(name, forget);
      $("profiles").append(row);
    }
    status(errors[result.last_error] || (networks.length ?
      "사용할 Wi-Fi를 선택하세요." : "검색된 Wi-Fi가 없습니다. 이름을 직접 입력할 수 있습니다."),
      Boolean(result.last_error));
    updateForm();
  } catch (error) {
    status(error.message, true);
  } finally {
    $("refresh").disabled = submitted;
  }
}

$("refresh").addEventListener("click", refresh);
$("networks").addEventListener("change", () => {
  $("manual").open = false;
  resetPassword();
  updateForm();
});
$("manual").addEventListener("toggle", () => {
  resetPassword();
  updateForm();
});
$("ssid").addEventListener("input", updateForm);
$("security").addEventListener("change", () => {
  resetPassword();
  updateForm();
});
$("toggle").addEventListener("click", () => {
  const showing = $("password").type === "text";
  $("password").type = showing ? "password" : "text";
  $("toggle").textContent = showing ? "보기" : "숨기기";
  $("toggle").setAttribute("aria-pressed", String(!showing));
});
$("connect").addEventListener("submit", async (event) => {
  event.preventDefault();
  const network = selected();
  if (!network || submitted) return;
  submitted = true;
  updateForm();
  const password = $("password-field").hidden ? "" : $("password").value;
  const message = "Wi-Fi 연결을 시도합니다. 설정용 Wi-Fi 연결이 잠시 끊어질 수 있습니다. 연결에 성공하면 라디오가 자동으로 재생됩니다. 연결에 실패하면 설정용 Wi-Fi가 다시 나타납니다.";
  status(message);
  try {
    await api("connect", { ...network, password });
    $("password").value = "";
  } catch (error) {
    status(error.message, true);
    submitted = false;
    updateForm();
  }
});
$("cancel").addEventListener("click", async () => {
  try {
    await api("cancel", {});
    status("기존 Wi-Fi에 다시 연결합니다.");
  } catch (error) {
    status(error.message, true);
  }
});
const confirmation = $("confirm-power");
$("power").addEventListener("click", () => {
  confirmation.returnValue = "";
  confirmation.showModal();
});
confirmation.addEventListener("close", async () => {
  if (confirmation.returnValue !== "poweroff" || !csrf || submitted) return;
  submitted = true;
  updateForm();
  $("power").textContent = "종료 중…";
  status("라즈베리파이 종료를 요청하는 중입니다.");
  try {
    await api("poweroff", {});
    status("라즈베리파이를 종료합니다. 곧 설정용 Wi-Fi 연결이 끊깁니다.");
  } catch (error) {
    submitted = false;
    $("power").textContent = "라즈베리파이 전원 끄기";
    updateForm();
    status(error.message, true);
  }
});
async function start() {
  try {
    csrf = (await api("session")).csrf;
    updateForm();
    await refresh();
  } catch (error) {
    status(error.message, true);
  }
}
start();
setInterval(() => {
  if (csrf && !submitted && document.visibilityState === "visible") {
    api("heartbeat", {}).catch(() => {});
  }
}, 15000);
